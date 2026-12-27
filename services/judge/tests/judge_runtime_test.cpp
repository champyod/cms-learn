#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/runtime_config.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/worker.hpp>
#include <cms/obs/observability.hpp>

#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <sodium.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using cms::judge::runtime::EnvironmentLookup;

std::atomic<int> g_failures{0};

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    g_failures.fetch_add(1);
  }
}

struct TempDirectory {
  std::filesystem::path path;

  explicit TempDirectory(const std::string& name) {
    path = std::filesystem::temp_directory_path() /
           ("cms-judge-runtime-test-" + name + "-" + std::to_string(::getpid()));
    std::error_code error;
    std::filesystem::remove_all(path, error);
    std::filesystem::create_directories(path, error);
  }

  ~TempDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }

  TempDirectory(const TempDirectory&) = delete;
  auto operator=(const TempDirectory&) -> TempDirectory& = delete;
};

auto deploy_dir() -> std::filesystem::path {
  return std::filesystem::path{CMS_NSJAIL_DEPLOY_DIR};
}

auto env_lookup(std::map<std::string, std::string> values) -> EnvironmentLookup {
  return [values = std::move(values)](std::string_view key) -> std::string {
    const auto found = values.find(std::string{key});
    return found == values.end() ? std::string{} : found->second;
  };
}

auto write_script(const std::filesystem::path& path, std::string_view text) -> void {
  auto output = std::ofstream{path};
  output << text;
  output.close();
  std::filesystem::permissions(path,
                               std::filesystem::perms::owner_all |
                                   std::filesystem::perms::group_read |
                                   std::filesystem::perms::group_exec,
                               std::filesystem::perm_options::replace);
}

auto listen_loopback(std::uint16_t& port) -> int {
  const auto fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      ::listen(fd, 8) != 0) {
    ::close(fd);
    return -1;
  }
  socklen_t length = sizeof(address);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    ::close(fd);
    return -1;
  }
  port = ntohs(address.sin_port);
  return fd;
}

auto send_all(int fd, std::string_view text) -> bool {
  std::size_t offset = 0;
  while (offset < text.size()) {
    const auto sent = ::send(fd, text.data() + offset, text.size() - offset, MSG_NOSIGNAL);
    if (sent <= 0) {
      return false;
    }
    offset += static_cast<std::size_t>(sent);
  }
  return true;
}

auto wait_until(const std::function<bool()>& ready) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return ready();
}

auto lowered(std::string text) -> std::string {
  for (char& ch : text) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return text;
}

auto split_tokens(std::string_view line) -> std::vector<std::string_view> {
  auto tokens = std::vector<std::string_view>{};
  auto rest = line;
  while (!rest.empty()) {
    const auto space = rest.find(' ');
    if (space == std::string_view::npos) {
      tokens.push_back(rest);
      break;
    }
    if (space > 0) {
      tokens.push_back(rest.substr(0, space));
    }
    rest = rest.substr(space + 1);
  }
  return tokens;
}

auto parse_size(std::string_view text) -> std::optional<std::size_t> {
  std::size_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  return ec == std::errc{} && ptr == text.data() + text.size() ? std::optional{value}
                                                               : std::nullopt;
}

auto parse_header_block(std::string_view block)
    -> std::vector<std::pair<std::string, std::string>> {
  auto headers = std::vector<std::pair<std::string, std::string>>{};
  const auto first_end = block.find("\r\n");
  auto rest = first_end == std::string_view::npos
                  ? std::string_view{}
                  : block.substr(first_end + 2);
  while (!rest.empty()) {
    const auto newline = rest.find("\r\n");
    const auto line = newline == std::string_view::npos ? rest : rest.substr(0, newline);
    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
      auto value = line.substr(colon + 1);
      while (!value.empty() && value.front() == ' ') {
        value = value.substr(1);
      }
      headers.emplace_back(std::string{line.substr(0, colon)}, std::string{value});
    }
    if (newline == std::string_view::npos) {
      break;
    }
    rest = rest.substr(newline + 2);
  }
  return headers;
}

class FakeS3Server {
 public:
  FakeS3Server() {
    listen_fd_ = listen_loopback(port_);
    expect(listen_fd_ >= 0, "fake S3 server listens");
    thread_ = std::thread([this] { serve(); });
  }

  ~FakeS3Server() {
    stop_.store(true);
    ::shutdown(listen_fd_, SHUT_RDWR);
    if (thread_.joinable()) {
      thread_.join();
    }
    ::close(listen_fd_);
  }

  FakeS3Server(const FakeS3Server&) = delete;
  auto operator=(const FakeS3Server&) -> FakeS3Server& = delete;

  auto endpoint() const -> std::string { return "http://127.0.0.1:" + std::to_string(port_); }

  void set_object(const std::string& path, std::string body) {
    const auto lock = std::lock_guard{mutex_};
    objects_[path] = std::move(body);
  }

  auto request_line() const -> std::string {
    const auto lock = std::lock_guard{mutex_};
    return request_line_;
  }

  auto authorization() const -> std::string {
    const auto lock = std::lock_guard{mutex_};
    return authorization_;
  }

  auto host_header() const -> std::string {
    const auto lock = std::lock_guard{mutex_};
    return host_header_;
  }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listen_fd_, POLLIN, 0};
      if (::poll(&descriptor, 1, 50) <= 0) {
        continue;
      }
      const auto client = ::accept(listen_fd_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      handle(client);
      ::close(client);
    }
  }

  void record_request(std::string_view head) {
    const auto line_end = head.find("\r\n");
    const auto first = std::string{line_end == std::string_view::npos ? head : head.substr(0, line_end)};
    const auto lock = std::lock_guard{mutex_};
    request_line_ = first;
    auto rest = line_end == std::string_view::npos ? std::string_view{} : head.substr(line_end + 2);
    while (!rest.empty()) {
      const auto newline = rest.find("\r\n");
      const auto line = newline == std::string_view::npos ? rest : rest.substr(0, newline);
      const auto colon = line.find(':');
      if (colon != std::string_view::npos) {
        auto value = line.substr(colon + 1);
        while (!value.empty() && value.front() == ' ') {
          value = value.substr(1);
        }
        const auto name = lowered(std::string{line.substr(0, colon)});
        if (name == "authorization") {
          authorization_ = std::string{value};
        } else if (name == "host") {
          host_header_ = std::string{value};
        }
      }
      if (newline == std::string_view::npos) {
        break;
      }
      rest = rest.substr(newline + 2);
    }
  }

  void handle(int client) {
    auto request = std::string{};
    auto buffer = std::array<char, 4096>{};
    while (request.find("\r\n\r\n") == std::string::npos) {
      const auto count = ::recv(client, buffer.data(), buffer.size(), 0);
      if (count <= 0) {
        return;
      }
      request.append(buffer.data(), static_cast<std::size_t>(count));
      if (request.size() > 64U * 1024U) {
        return;
      }
    }
    const auto head = std::string_view{request}.substr(0, request.find("\r\n\r\n"));
    record_request(head);
    const auto tokens = split_tokens(head.substr(0, head.find("\r\n")));
    const auto path = tokens.size() > 1 ? std::string{tokens[1]} : std::string{};
    auto found = false;
    auto body = std::string{};
    {
      const auto lock = std::lock_guard{mutex_};
      const auto entry = objects_.find(path);
      if (entry != objects_.end()) {
        found = true;
        body = entry->second;
      }
    }
    const auto status = found ? "200 OK" : "404 Not Found";
    send_all(client, "HTTP/1.1 " + std::string{status} + "\r\nContent-Length: " +
                         std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
  }

  std::atomic<bool> stop_{false};
  std::uint16_t port_{0};
  int listen_fd_{-1};
  std::thread thread_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string> objects_;
  std::string request_line_;
  std::string authorization_;
  std::string host_header_;
};

struct ScriptedDelivery {
  std::string subject;
  std::string reply;
  std::string payload;
  std::vector<std::pair<std::string, std::string>> headers;
};

struct CapturedPublish {
  std::string subject;
  std::string reply;
  std::string payload;
  std::vector<std::pair<std::string, std::string>> headers;
};

class FakeNatsServer {
 public:
  FakeNatsServer() {
    listen_fd_ = listen_loopback(port_);
    expect(listen_fd_ >= 0, "fake NATS server listens");
    thread_ = std::thread([this] { serve(); });
  }

  ~FakeNatsServer() {
    stop_.store(true);
    ::shutdown(listen_fd_, SHUT_RDWR);
    const auto client = client_.load();
    if (client >= 0) {
      ::shutdown(client, SHUT_RDWR);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    ::close(listen_fd_);
  }

  FakeNatsServer(const FakeNatsServer&) = delete;
  auto operator=(const FakeNatsServer&) -> FakeNatsServer& = delete;

  auto url() const -> std::string { return "nats://127.0.0.1:" + std::to_string(port_); }

  void enqueue_delivery(ScriptedDelivery delivery) {
    const auto lock = std::lock_guard{mutex_};
    deliveries_.push_back(std::move(delivery));
  }

  auto published_count() -> std::size_t {
    const auto lock = std::lock_guard{mutex_};
    return published_.size();
  }

  auto published(std::size_t index) -> CapturedPublish {
    const auto lock = std::lock_guard{mutex_};
    return published_.at(index);
  }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listen_fd_, POLLIN, 0};
      if (::poll(&descriptor, 1, 50) <= 0) {
        continue;
      }
      const auto client = ::accept(listen_fd_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      client_.store(client);
      serve_client(client);
      ::close(client);
      client_.store(-1);
    }
  }

  void serve_client(int client) {
    if (!send_all(client,
                  "INFO {\"server_id\":\"test\",\"version\":\"1.0.0\",\"proto\":1,"
                  "\"headers\":true,\"max_payload\":1048576}\r\n")) {
      return;
    }
    auto buffer = std::string{};
    auto bytes = std::array<char, 8192>{};
    while (!stop_.load()) {
      pollfd descriptor{client, POLLIN, 0};
      if (::poll(&descriptor, 1, 50) <= 0) {
        continue;
      }
      const auto count = ::recv(client, bytes.data(), bytes.size(), 0);
      if (count <= 0) {
        return;
      }
      buffer.append(bytes.data(), static_cast<std::size_t>(count));
      if (!process_buffer(client, buffer)) {
        return;
      }
    }
  }

  auto process_buffer(int client, std::string& buffer) -> bool {
    while (true) {
      const auto line_end = buffer.find("\r\n");
      if (line_end == std::string::npos) {
        return true;
      }
      const auto tokens = split_tokens(std::string_view{buffer}.substr(0, line_end));
      if (tokens.empty()) {
        buffer.erase(0, line_end + 2);
        continue;
      }
      const auto command = tokens[0];
      if (command == "CONNECT") {
        buffer.erase(0, line_end + 2);
        continue;
      }
      if (command == "PING") {
        buffer.erase(0, line_end + 2);
        if (!send_all(client, "PONG\r\n")) {
          return false;
        }
        continue;
      }
      if (command == "SUB") {
        buffer.erase(0, line_end + 2);
        continue;
      }
      if (command != "PUB" && command != "HPUB") {
        buffer.erase(0, line_end + 2);
        continue;
      }
      const bool is_hpub = command == "HPUB";
      const bool valid_sizes = is_hpub ? (tokens.size() == 4 || tokens.size() == 5)
                                       : (tokens.size() == 3 || tokens.size() == 4);
      if (!valid_sizes) {
        buffer.erase(0, line_end + 2);
        continue;
      }
      const bool has_reply = is_hpub ? tokens.size() == 5 : tokens.size() == 4;
      std::size_t header_bytes = 0;
      auto parsed_total = parse_size(tokens.back());
      if (!parsed_total.has_value()) {
        return true;
      }
      if (is_hpub) {
        auto parsed_header = parse_size(tokens[tokens.size() - 2]);
        if (!parsed_header.has_value()) {
          return true;
        }
        header_bytes = *parsed_header;
      }
      const auto total_bytes = *parsed_total;
      if (buffer.size() < line_end + 2 + total_bytes + 2) {
        return true;
      }
      auto message = CapturedPublish{};
      message.subject = std::string{tokens[1]};
      message.reply = has_reply ? std::string{tokens[2]} : std::string{};
      const auto body = std::string_view{buffer}.substr(line_end + 2, total_bytes);
      message.payload = std::string{body.substr(header_bytes)};
      if (is_hpub) {
        message.headers = parse_header_block(body.substr(0, header_bytes));
      }
      buffer.erase(0, line_end + 2 + total_bytes + 2);
      handle_publish(client, message);
    }
  }

  void handle_publish(int client, const CapturedPublish& message) {
    {
      const auto lock = std::lock_guard{mutex_};
      published_.push_back(message);
    }
    if (message.subject.starts_with("$JS.API.CONSUMER.DURABLE.CREATE.")) {
      const auto response = std::string{
          "{\"stream_name\":\"CMS_JUDGE_JOBS\",\"config\":{\"durable_name\":\"judge-workers\"}}"};
      send_all(client, "MSG " + message.reply + " 1 " + std::to_string(response.size()) + "\r\n" +
                           response + "\r\n");
      return;
    }
    if (!message.subject.starts_with("$JS.API.CONSUMER.MSG.NEXT.")) {
      return;
    }
    auto delivery = std::optional<ScriptedDelivery>{};
    {
      const auto lock = std::lock_guard{mutex_};
      if (!deliveries_.empty()) {
        delivery = deliveries_.front();
        deliveries_.erase(deliveries_.begin());
      }
    }
    if (!delivery.has_value()) {
      return;
    }
    auto header_block = std::string{"NATS/1.0\r\n"};
    for (const auto& [name, value] : delivery->headers) {
      header_block += name + ": " + value + "\r\n";
    }
    header_block += "\r\n";
    const auto total = header_block.size() + delivery->payload.size();
    send_all(client, "HMSG " + delivery->subject + " 1 " + delivery->reply + " " +
                         std::to_string(header_block.size()) + " " + std::to_string(total) + "\r\n" +
                         header_block + delivery->payload + "\r\n");
  }

  std::atomic<bool> stop_{false};
  std::atomic<int> client_{-1};
  std::uint16_t port_{0};
  int listen_fd_{-1};
  std::thread thread_;
  mutable std::mutex mutex_;
  std::vector<ScriptedDelivery> deliveries_;
  std::vector<CapturedPublish> published_;
};

auto nats_config(const FakeNatsServer& server) -> cms::judge::runtime::NatsConfig {
  auto parsed = cms::judge::runtime::parse_nats_url(server.url(), "cms-judge");
  expect(parsed.has_value(), "fake NATS URL parses");
  return parsed.has_value() ? *parsed : cms::judge::runtime::NatsConfig{};
}

auto valid_job_headers(std::string_view msg_id, std::string_view request_id)
    -> std::vector<std::pair<std::string, std::string>> {
  return {
      {"Nats-Msg-Id", std::string{msg_id}},
      {"traceparent", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01"},
      {"x-request-id", std::string{request_id}},
      {"x-cms-proto-type", std::string{cms::judge::wire::JUDGE_JOB_PROTO_TYPE}},
  };
}

auto payload_string(const std::vector<std::byte>& payload) -> std::string {
  return std::string{reinterpret_cast<const char*>(payload.data()), payload.size()};
}

class CapturePublisher final : public cms::judge::nsjail::EventPublisher {
 public:
  auto publish(const cms::judge::nsjail::PublishedEvent& event) -> cms::Result<void> override {
    events.push_back(event);
    return {};
  }

  std::vector<cms::judge::nsjail::PublishedEvent> events;
};

void test_event_traceparent_fallback() {
  auto publisher = CapturePublisher{};
  auto job = cms::judge::wire::JudgeJob{};
  job.job_id = "job-1";
  job.job_kind = cms::judge::wire::JudgeJobKind::submission;
  auto event = cms::judge::wire::JudgeEvent{};
  event.event_kind = cms::judge::wire::JudgeEventKind::compiling;
  const auto published = cms::judge::nsjail::publish_judge_event(publisher, job, event);
  expect(published.has_value() && publisher.events.size() == 1,
         "event publishes when the job carries no traceparent");
  if (!publisher.events.empty()) {
    auto traceparent = std::string{};
    for (const auto& [name, value] : publisher.events[0].headers) {
      if (name == "traceparent") {
        traceparent = value;
      }
    }
    expect(cms::obs::parse_traceparent(traceparent).has_value(),
           "default event traceparent is a valid W3C traceparent");
  }
}

void test_nats_url() {
  const auto plain = cms::judge::runtime::parse_nats_url("nats://nats:4222", "cms-judge");
  expect(plain.has_value() && plain->host == "nats" && plain->port == "4222" &&
             plain->username.empty() && plain->client_name == "cms-judge",
         "nats URL without credentials parses");
  const auto credentials = cms::judge::runtime::parse_nats_url("nats://user:pass@nats:4222", "cms-judge");
  expect(credentials.has_value() && credentials->username == "user" && credentials->password == "pass",
         "nats URL credentials parse");
  const auto default_port = cms::judge::runtime::parse_nats_url("nats://nats", "cms-judge");
  expect(default_port.has_value() && default_port->port == "4222", "nats URL defaults to port 4222");
  expect(!cms::judge::runtime::parse_nats_url("http://nats:4222", "cms-judge").has_value(),
         "nats URL rejects a foreign scheme");
  expect(!cms::judge::runtime::parse_nats_url("nats://user@nats:4222", "cms-judge").has_value(),
         "nats URL rejects malformed credentials");
  expect(!cms::judge::runtime::parse_nats_url("nats://nats:99999", "cms-judge").has_value(),
         "nats URL rejects an out-of-range port");
}

void test_consumer_request() {
  auto options = cms::judge::runtime::JudgeJobConsumerOptions{};
  const auto request = cms::judge::runtime::build_job_consumer_request(options);
  expect(request.has_value(), "consumer create request builds");
  if (request.has_value()) {
    expect(request->subject == "$JS.API.CONSUMER.DURABLE.CREATE.CMS_JUDGE_JOBS.judge-workers",
           "consumer create subject targets the durable judge-workers consumer");
    expect(request->payload.find("\"ack_wait\":180000000000") != std::string::npos,
           "consumer request sets ack_wait to 180000 ms");
    expect(request->payload.find("\"max_deliver\":3") != std::string::npos,
           "consumer request sets max_deliver 3");
    expect(request->payload.find("\"max_ack_pending\":64") != std::string::npos,
           "consumer request sets max_ack_pending 64");
    expect(request->payload.find("\"filter_subject\":\"cms.judge.jobs.>\"") != std::string::npos,
           "consumer request filters cms.judge.jobs.>");
    expect(request->payload.find("\"ack_policy\":\"explicit\"") != std::string::npos,
           "consumer request uses explicit ack");
  }
}

auto valid_environment(const TempDirectory& root) -> std::map<std::string, std::string> {
  write_script(root.path / "nsjail", "#!/bin/sh\nexit 0\n");
  std::filesystem::create_directories(root.path / "cgroup");
  std::filesystem::create_directories(root.path / "scratch");
  return {
      {"CMS_NATS_URL", "nats://user:pass@nats:4222"},
      {"CMS_JUDGE_NSJAIL_CONFIG", deploy_dir().string()},
      {"CMS_JUDGE_NSJAIL_PATH", (root.path / "nsjail").string()},
      {"CMS_JUDGE_CGROUP_ROOT", (root.path / "cgroup").string()},
      {"CMS_JUDGE_SCRATCH_ROOT", (root.path / "scratch").string()},
      {"CMS_JUDGE_ACK_WAIT_MS", "180000"},
      {"CMS_S3_ENDPOINT", "http://garage:3900"},
      {"AWS_ACCESS_KEY_ID", "access"},
      {"AWS_SECRET_ACCESS_KEY", "secret"},
  };
}

void test_missing_runtime_keys() {
  const auto missing = cms::judge::runtime::load_runtime_config(env_lookup({}));
  expect(!missing.has_value() && missing.error().code == cms::ErrorCode::invalid_argument,
         "empty environment is invalid");
  if (!missing.has_value()) {
    for (const auto* key : {"CMS_NATS_URL", "CMS_JUDGE_NSJAIL_CONFIG", "CMS_JUDGE_NSJAIL_PATH",
                            "CMS_JUDGE_CGROUP_ROOT", "CMS_JUDGE_SCRATCH_ROOT",
                            "CMS_JUDGE_ACK_WAIT_MS", "CMS_S3_ENDPOINT", "AWS_ACCESS_KEY_ID",
                            "AWS_SECRET_ACCESS_KEY"}) {
      expect(missing.error().message.find(key) != std::string::npos,
             std::string{"runtime error names "} + key);
    }
  }
  const auto bad_ack = cms::judge::runtime::load_runtime_config(env_lookup({
      {"CMS_NATS_URL", "http://nats:4222"},
      {"CMS_JUDGE_ACK_WAIT_MS", "abc"},
      {"AWS_SECRET_ACCESS_KEY", "very-secret-key-value"},
  }));
  expect(!bad_ack.has_value(), "invalid environment is rejected");
  if (!bad_ack.has_value()) {
    expect(bad_ack.error().message.find("CMS_NATS_URL") != std::string::npos,
           "runtime error names an invalid NATS URL");
    expect(bad_ack.error().message.find("CMS_JUDGE_ACK_WAIT_MS") != std::string::npos,
           "runtime error names an invalid ack wait");
    expect(bad_ack.error().message.find("very-secret-key-value") == std::string::npos,
           "runtime error never prints secret values");
  }
}

void test_valid_runtime_config() {
  const auto root = TempDirectory{"config"};
  auto values = valid_environment(root);
  const auto loaded = cms::judge::runtime::load_runtime_config(env_lookup(values));
  expect(loaded.has_value(), "valid environment loads");
  if (loaded.has_value()) {
    expect(loaded->nats_mode.nats.host == "nats" && loaded->nats_mode.nats.username == "user" &&
               loaded->nats_mode.nats.password == "pass",
           "runtime config carries parsed NATS credentials");
    expect(loaded->nats_mode.nats.client_name == "cms-judge", "runtime config sets the judge client name");
    expect(loaded->nats_mode.ack_wait_ms == 180000, "runtime config carries ack wait ms");
    expect(loaded->nats_mode.ready_file == "/run/cmslearn/judge-ready",
           "ready file defaults to /run/cmslearn/judge-ready");
    expect(loaded->nats_mode.s3.region == "us-east-1", "S3 region defaults to us-east-1");
    expect(loaded->nats_mode.s3.deadline_seconds == 30, "S3 deadline defaults to 30 seconds");
    expect(loaded->worker.manifest.languages.size() == 10, "runtime manifest loads all ten profiles");
  }
  values["CMS_JUDGE_READY_FILE"] = (root.path / "run" / "judge-ready").string();
  values["CMS_S3_REGION"] = "eu-west-1";
  values["CMS_S3_DEADLINE_SECONDS"] = "7";
  const auto overridden = cms::judge::runtime::load_runtime_config(env_lookup(values));
  expect(overridden.has_value(), "valid overrides load");
  if (overridden.has_value()) {
    expect(overridden->nats_mode.ready_file == (root.path / "run" / "judge-ready").string(),
           "ready file override is respected");
    expect(overridden->nats_mode.s3.region == "eu-west-1", "S3 region override is respected");
    expect(overridden->nats_mode.s3.deadline_seconds == 7, "S3 deadline override is respected");
  }
}

void test_invalid_runtime_paths() {
  const auto root = TempDirectory{"paths"};
  auto values = valid_environment(root);
  values["CMS_JUDGE_NSJAIL_PATH"] = (root.path / "missing-nsjail").string();
  values["CMS_JUDGE_CGROUP_ROOT"] = (root.path / "missing-cgroup").string();
  values["CMS_S3_ENDPOINT"] = "garage:3900";
  const auto loaded = cms::judge::runtime::load_runtime_config(env_lookup(values));
  expect(!loaded.has_value(), "invalid paths are rejected");
  if (!loaded.has_value()) {
    expect(loaded.error().message.find("CMS_JUDGE_NSJAIL_PATH") != std::string::npos,
           "runtime error names the missing nsjail path");
    expect(loaded.error().message.find("CMS_JUDGE_CGROUP_ROOT") != std::string::npos,
           "runtime error names the missing cgroup root");
    expect(loaded.error().message.find("CMS_S3_ENDPOINT") != std::string::npos,
           "runtime error names the malformed S3 endpoint");
  }
  auto bad_deploy = valid_environment(root);
  bad_deploy["CMS_JUDGE_NSJAIL_CONFIG"] = (root.path / "no-deploy").string();
  const auto deploy_failure = cms::judge::runtime::load_runtime_config(env_lookup(bad_deploy));
  expect(!deploy_failure.has_value() &&
             deploy_failure.error().message.find("CMS_JUDGE_NSJAIL_CONFIG") != std::string::npos,
         "runtime error names a missing nsjail deploy directory");
}

void test_ready_file() {
  const auto root = TempDirectory{"ready"};
  const auto path = root.path / "run" / "judge-ready";
  const auto stale = cms::judge::runtime::write_ready_file((root.path / "stale").string());
  cms::judge::runtime::remove_ready_file((root.path / "stale").string());
  expect(stale.has_value() && !std::filesystem::exists(root.path / "stale"),
         "ready marker is removed by remove_ready_file");
  const auto written = cms::judge::runtime::write_ready_file(path.string());
  expect(written.has_value() && std::filesystem::is_regular_file(path),
         "ready marker is written atomically");
  auto input = std::ifstream{path};
  auto text = std::string{};
  std::getline(input, text);
  expect(text == "ready", "ready marker content is stable");
  const auto rewritten = cms::judge::runtime::write_ready_file(path.string());
  expect(rewritten.has_value() && std::filesystem::is_regular_file(path),
         "ready marker can be rewritten");
}

void test_s3_reader() {
  auto server = FakeS3Server{};
  server.set_object("/submissions/submissions/run-1/solution.cpp", "int main() {}\n");
  const auto config = cms::judge::runtime::S3Config{
      .endpoint = server.endpoint(),
      .region = "us-east-1",
      .access_key_id = "test-access",
      .secret_access_key = "test-secret",
      .deadline_seconds = 5,
  };
  expect(cms::judge::runtime::validate_s3_config(config).has_value(), "valid S3 config is accepted");
  auto reader = cms::judge::runtime::S3BundleReader{config};
  const auto ref = cms::judge::wire::ObjectRef{
      .bucket = "submissions",
      .key = "submissions/run-1/solution.cpp",
      .sha256_hex = std::string(64, 'a'),
      .size_bytes = 15,
  };
  const auto bundle = reader.read_bundle(ref);
  expect(bundle.has_value() && *bundle == "int main() {}\n", "S3 reader returns the signed object");
  expect(server.request_line() == "GET /submissions/submissions/run-1/solution.cpp HTTP/1.1",
         "S3 reader signs the ObjectRef bucket and key path");
  expect(server.authorization().starts_with("AWS4-HMAC-SHA256 Credential=test-access/"),
         "S3 GetObject carries a SigV4 Authorization header");
  expect(server.authorization().find("SignedHeaders=host;x-amz-content-sha256;x-amz-date") !=
             std::string::npos,
         "S3 SigV4 signed headers match the request");
  expect(server.host_header().starts_with("127.0.0.1:"), "S3 Host header carries the endpoint authority");
  auto missing_ref = ref;
  missing_ref.key = "submissions/run-1/missing.cpp";
  const auto missing = reader.read_bundle(missing_ref);
  expect(!missing.has_value() && missing.error().code == cms::ErrorCode::not_found,
         "S3 reader maps a missing object to not_found");
  auto unsafe_ref = ref;
  unsafe_ref.key = "../escape";
  expect(!reader.read_bundle(unsafe_ref).has_value(), "S3 reader rejects an unsafe key");
  auto oversized_ref = ref;
  oversized_ref.size_bytes = 512LL * 1024 * 1024 + 1;
  expect(!reader.read_bundle(oversized_ref).has_value(), "S3 reader enforces the bundle size cap");

  const auto first = cms::judge::runtime::S3BundleReader::sign_request(
      "GET", "/test.txt", "examplebucket.s3.amazonaws.com",
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "20130524T000000Z",
      "us-east-1", "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
  const auto second = cms::judge::runtime::S3BundleReader::sign_request(
      "GET", "/test.txt", "examplebucket.s3.amazonaws.com",
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "20130524T000000Z",
      "us-east-1", "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
  const auto changed = cms::judge::runtime::S3BundleReader::sign_request(
      "GET", "/test.txt", "examplebucket.s3.amazonaws.com",
      "0000000000000000000000000000000000000000000000000000000000000000", "20130524T000000Z",
      "us-east-1", "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
  expect(first == second && first != changed, "S3 signature is deterministic and payload-bound");
  const auto signature_pos = first.find("Signature=");
  expect(signature_pos != std::string::npos && first.size() == signature_pos + 10 + 64,
         "S3 signature carries 64 hex characters");
}

void test_nats_stream() {
  auto server = FakeNatsServer{};
  auto options = cms::judge::runtime::JudgeJobConsumerOptions{};
  options.pull_expires_ms = 200;
  auto stream = cms::judge::runtime::JetStreamJobStream{nats_config(server), options};
  expect(stream.connect().has_value(), "judge job stream connects and ensures the consumer");
  const auto ack1 = std::string{"$JS.ACK.CMS_JUDGE_JOBS.judge-workers.1.1.1.1700000000000000000.0"};
  const auto ack2 = std::string{"$JS.ACK.CMS_JUDGE_JOBS.judge-workers.2.2.2.1700000000000000001.0"};
  const auto ack3 = std::string{"$JS.ACK.CMS_JUDGE_JOBS.judge-workers.3.3.3.1700000000000000002.0"};
  server.enqueue_delivery({.subject = "cms.judge.jobs.submission",
                           .reply = ack1,
                           .payload = "job-one",
                           .headers = valid_job_headers("msg-1", "req-1")});
  server.enqueue_delivery({.subject = "cms.judge.jobs.submission",
                           .reply = ack2,
                           .payload = "job-two",
                           .headers = valid_job_headers("msg-2", "req-2")});
  const auto first = stream.next_message();
  expect(first.has_value() && first->has_value(), "first job message is pulled");
  if (first.has_value() && first->has_value()) {
    expect((*first)->subject == "cms.judge.jobs.submission", "job subject is preserved");
    expect(payload_string((*first)->payload) == "job-one", "job payload is preserved");
    expect((*first)->ack_token == ack1, "job ack token is the JetStream reply subject");
    expect((*first)->delivery_count == 1, "job delivery count is parsed from the reply");
    expect(stream.acknowledge((*first)->ack_token).has_value(), "explicit ack is written");
    expect(stream.extend_progress((*first)->ack_token).has_value(), "InProgress heartbeat is written");
  }
  const auto second = stream.next_message();
  expect(second.has_value() && second->has_value() && (*second)->delivery_count == 2,
         "redelivery count is parsed from the reply");
  server.enqueue_delivery({.subject = "cms.judge.jobs.submission",
                           .reply = ack3,
                           .payload = "job-three",
                           .headers = {
                               {"Nats-Msg-Id", "msg-3"},
                               {"traceparent", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01"},
                               {"x-cms-proto-type", "cms.v1.JudgeJob"},
                           }});
  const auto third = stream.next_message();
  expect(third.has_value() && !third->has_value(),
         "a job with missing mandatory headers is negative-acknowledged and skipped");
  expect(wait_until([&server] { return server.published_count() >= 7; }),
         "all stream protocol writes reached the fake NATS server");
  auto create_seen = false;
  auto ack_seen = false;
  auto wpi_seen = false;
  auto nak_seen = false;
  for (std::size_t index = 0; index < server.published_count(); ++index) {
    const auto entry = server.published(index);
    if (entry.subject == "$JS.API.CONSUMER.DURABLE.CREATE.CMS_JUDGE_JOBS.judge-workers" &&
        entry.payload.find("\"ack_wait\":180000000000") != std::string::npos) {
      create_seen = true;
    }
    if (entry.subject == ack1 && entry.payload == "+ACK") {
      ack_seen = true;
    }
    if (entry.subject == ack1 && entry.payload == "+WPI") {
      wpi_seen = true;
    }
    if (entry.subject == ack3 && entry.payload == "-NAK") {
      nak_seen = true;
    }
  }
  expect(create_seen, "durable consumer create request carries ack_wait 180000");
  expect(ack_seen, "stream sends explicit +ACK to the reply subject");
  expect(wpi_seen, "stream sends +WPI heartbeats to the reply subject");
  expect(nak_seen, "stream sends -NAK for a malformed job message");
}

void test_nats_publisher() {
  auto server = FakeNatsServer{};
  auto publisher = cms::judge::runtime::NatsEventPublisher{nats_config(server)};
  expect(publisher.connect().has_value(), "event publisher connects");
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Nats-Msg-Id", "job-1:1"},
      {"traceparent", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01"},
      {"x-request-id", "req-1"},
      {"x-cms-proto-type", "cms.v1.JudgeEvent"},
  };
  auto payload = std::vector<std::byte>{};
  const auto text = std::string_view{"event-payload"};
  for (const char ch : text) {
    payload.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
  const auto event = cms::judge::nsjail::PublishedEvent{
      .subject = "cms.judge.events.submission.job-1",
      .headers = headers,
      .payload = payload,
  };
  expect(publisher.publish(event).has_value(), "event publisher writes an HPUB message");
  expect(wait_until([&server] { return server.published_count() >= 1; }),
         "publisher message reached the fake NATS server");
  if (server.published_count() >= 1) {
    const auto captured = server.published(0);
    expect(captured.subject == "cms.judge.events.submission.job-1", "event subject is unchanged");
    expect(captured.headers == headers, "event headers are unchanged");
    expect(captured.payload == "event-payload", "event payload is unchanged");
  }
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "libsodium failed to initialize\n";
    return 1;
  }
  try {
    test_nats_url();
    test_consumer_request();
    test_event_traceparent_fallback();
    test_missing_runtime_keys();
    test_valid_runtime_config();
    test_invalid_runtime_paths();
    test_ready_file();
    test_s3_reader();
    test_nats_stream();
    test_nats_publisher();
  } catch (const std::exception& error) {
    std::cerr << "uncaught exception: " << error.what() << '\n';
    return 1;
  }
  if (g_failures.load() != 0) {
    std::cerr << g_failures.load() << " judge runtime test(s) failed\n";
    return 1;
  }
  std::cout << "cms_judge_runtime_tests: all checks passed\n";
  return 0;
}
