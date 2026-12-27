#include <cms/judge/handoff.hpp>
#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/runtime_config.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/worker.hpp>
#include <cms/obs/observability.hpp>

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <optional>
#include <poll.h>
#include <sodium.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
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

auto test_sandbox_uid() -> std::uint32_t {
  const auto uid = ::geteuid();
  return uid == 0 ? cms::judge::nsjail::DEFAULT_SANDBOX_OUTSIDE_UID
                  : static_cast<std::uint32_t>(uid);
}

auto test_sandbox_gid() -> std::uint32_t {
  const auto gid = ::getegid();
  return gid == 0 ? cms::judge::nsjail::DEFAULT_SANDBOX_OUTSIDE_GID
                  : static_cast<std::uint32_t>(gid);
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
  explicit FakeNatsServer(SSL_CTX* tls_ctx = nullptr) : ctx_(tls_ctx) {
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
  auto tls_url() const -> std::string { return "tls://localhost:" + std::to_string(port_); }
  auto port() const -> std::uint16_t { return port_; }

  auto connect_line() -> std::string {
    const auto lock = std::lock_guard{mutex_};
    return connect_line_;
  }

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
    if (!send_data(client,
                   "INFO {\"server_id\":\"test\",\"version\":\"1.0.0\",\"proto\":1,"
                   "\"headers\":true,\"max_payload\":1048576}\r\n")) {
      return;
    }
    if (ctx_ != nullptr) {
      ssl_ = SSL_new(ctx_);
      SSL_set_fd(ssl_, client);
      if (SSL_accept(ssl_) != 1) {
        SSL_free(ssl_);
        ssl_ = nullptr;
        return;
      }
    }
    auto buffer = std::string{};
    auto bytes = std::array<char, 8192>{};
    while (!stop_.load()) {
      pollfd descriptor{client, POLLIN, 0};
      if (::poll(&descriptor, 1, 50) <= 0) {
        continue;
      }
      const auto count = ssl_ != nullptr ? SSL_read(ssl_, bytes.data(), static_cast<int>(bytes.size()))
                                         : ::recv(client, bytes.data(), bytes.size(), 0);
      if (count <= 0) {
        break;
      }
      buffer.append(bytes.data(), static_cast<std::size_t>(count));
      if (!process_buffer(client, buffer)) {
        break;
      }
    }
    if (ssl_ != nullptr) {
      SSL_free(ssl_);
      ssl_ = nullptr;
    }
  }

  auto send_data(int client, std::string_view data) -> bool {
    if (ssl_ == nullptr) {
      return send_all(client, data);
    }
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto written =
          SSL_write(ssl_, data.data() + offset, static_cast<int>(data.size() - offset));
      if (written <= 0) {
        return false;
      }
      offset += static_cast<std::size_t>(written);
    }
    return true;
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
        {
          const auto lock = std::lock_guard{mutex_};
          connect_line_ = buffer.substr(0, line_end);
        }
        buffer.erase(0, line_end + 2);
        continue;
      }
      if (command == "PING") {
        buffer.erase(0, line_end + 2);
        if (!send_data(client, "PONG\r\n")) {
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
      send_data(client, "MSG " + message.reply + " 1 " + std::to_string(response.size()) + "\r\n" +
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
      header_block += name;
      header_block += ": ";
      header_block += value;
      header_block += "\r\n";
    }
    header_block += "\r\n";
    const auto total = header_block.size() + delivery->payload.size();
    send_data(client, "HMSG " + delivery->subject + " 1 " + delivery->reply + " " +
                          std::to_string(header_block.size()) + " " + std::to_string(total) +
                          "\r\n" + header_block + delivery->payload + "\r\n");
  }

  std::atomic<bool> stop_{false};
  std::atomic<int> client_{-1};
  std::uint16_t port_{0};
  int listen_fd_{-1};
  SSL_CTX* ctx_{nullptr};
  SSL* ssl_{nullptr};
  std::thread thread_;
  mutable std::mutex mutex_;
  std::vector<ScriptedDelivery> deliveries_;
  std::vector<CapturedPublish> published_;
  std::string connect_line_;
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
  const auto tls_plain = cms::judge::runtime::parse_nats_url("tls://nats:4222", "cms-judge");
  expect(tls_plain.has_value() && tls_plain->tls && tls_plain->host == "nats" &&
             tls_plain->port == "4222" && !cms::judge::runtime::parse_nats_url(
                                                "nats://nats:4222", "cms-judge")
                                                .value()
                                                .tls,
         "tls URL parses with the tls flag while nats URL stays plain");
  const auto tls_credentials =
      cms::judge::runtime::parse_nats_url("tls://user:pass@nats:4222", "cms-judge");
  expect(tls_credentials.has_value() && tls_credentials->tls && tls_credentials->username == "user" &&
             tls_credentials->password == "pass",
         "tls URL credentials parse");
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
      .ca_file = {},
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

struct GeneratedCert {
  EVP_PKEY* key{nullptr};
  X509* cert{nullptr};

  GeneratedCert() = default;
  GeneratedCert(const GeneratedCert&) = delete;
  auto operator=(const GeneratedCert&) -> GeneratedCert& = delete;
  GeneratedCert(GeneratedCert&& other) noexcept : key(other.key), cert(other.cert) {
    other.key = nullptr;
    other.cert = nullptr;
  }
  auto operator=(GeneratedCert&& other) noexcept -> GeneratedCert& {
    if (this != &other) {
      if (cert != nullptr) {
        X509_free(cert);
      }
      if (key != nullptr) {
        EVP_PKEY_free(key);
      }
      key = other.key;
      cert = other.cert;
      other.key = nullptr;
      other.cert = nullptr;
    }
    return *this;
  }

  ~GeneratedCert() {
    if (cert != nullptr) {
      X509_free(cert);
    }
    if (key != nullptr) {
      EVP_PKEY_free(key);
    }
  }
};

auto generate_key() -> EVP_PKEY* {
  auto* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
  if (ctx == nullptr || EVP_PKEY_keygen_init(ctx) <= 0 ||
      EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) <= 0) {
    if (ctx != nullptr) {
      EVP_PKEY_CTX_free(ctx);
    }
    return nullptr;
  }
  EVP_PKEY* key = nullptr;
  EVP_PKEY_keygen(ctx, &key);
  EVP_PKEY_CTX_free(ctx);
  return key;
}

auto add_extension(X509* cert, X509* issuer, int nid, const char* value) -> bool {
  X509V3_CTX ctx{};
  X509V3_set_ctx_nodb(&ctx);
  X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
  auto* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, const_cast<char*>(value));
  if (ext == nullptr) {
    return false;
  }
  const auto ok = X509_add_ext(cert, ext, -1) == 1;
  X509_EXTENSION_free(ext);
  return ok;
}

auto make_cert(std::string_view common_name, const GeneratedCert* issuer, std::int64_t serial,
               const char* san_value) -> GeneratedCert {
  auto out = GeneratedCert{};
  out.key = generate_key();
  out.cert = X509_new();
  X509_set_version(out.cert, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(out.cert), serial);
  X509_gmtime_adj(X509_get_notBefore(out.cert), -60);
  X509_gmtime_adj(X509_get_notAfter(out.cert), 3600);
  X509_set_pubkey(out.cert, out.key);
  auto* name = X509_NAME_new();
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                             reinterpret_cast<const unsigned char*>(common_name.data()),
                             static_cast<int>(common_name.size()), -1, 0);
  X509_set_subject_name(out.cert, name);
  X509_NAME_free(name);
  auto* issuer_cert = issuer != nullptr ? issuer->cert : out.cert;
  auto* issuer_key = issuer != nullptr ? issuer->key : out.key;
  X509_set_issuer_name(out.cert, X509_get_subject_name(issuer_cert));
  add_extension(out.cert, issuer_cert, NID_basic_constraints,
                issuer == nullptr ? "critical,CA:TRUE" : "critical,CA:FALSE");
  if (san_value != nullptr) {
    add_extension(out.cert, issuer_cert, NID_subject_alt_name, san_value);
  }
  X509_sign(out.cert, issuer_key, EVP_sha256());
  return out;
}

auto write_pem_cert(const std::filesystem::path& path, X509* cert) -> void {
  auto* file = ::fopen(path.c_str(), "wb");
  if (file != nullptr) {
    PEM_write_X509(file, cert);
    ::fclose(file);
  }
}

auto write_pem_key(const std::filesystem::path& path, EVP_PKEY* key) -> void {
  auto* file = ::fopen(path.c_str(), "wb");
  if (file != nullptr) {
    PEM_write_PrivateKey(file, key, nullptr, nullptr, 0, nullptr, nullptr);
    ::fclose(file);
  }
}

auto make_nats_server_ctx(const GeneratedCert& leaf, const GeneratedCert& ca) -> SSL_CTX* {
  auto* ctx = SSL_CTX_new(TLS_server_method());
  if (ctx == nullptr) {
    return nullptr;
  }
  if (SSL_CTX_use_certificate(ctx, leaf.cert) != 1 ||
      SSL_CTX_use_PrivateKey(ctx, leaf.key) != 1) {
    SSL_CTX_free(ctx);
    return nullptr;
  }
  X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), ca.cert);
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
  return ctx;
}

class FakeTlsS3Server {
 public:
  explicit FakeTlsS3Server(const GeneratedCert& leaf) {
    ctx_ = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate(ctx_, leaf.cert);
    SSL_CTX_use_PrivateKey(ctx_, leaf.key);
    listen_fd_ = listen_loopback(port_);
    thread_ = std::thread([this]() { serve(); });
  }

  FakeTlsS3Server(const FakeTlsS3Server&) = delete;
  auto operator=(const FakeTlsS3Server&) -> FakeTlsS3Server& = delete;

  ~FakeTlsS3Server() {
    stop_.store(true);
    if (listen_fd_ >= 0) {
      ::shutdown(listen_fd_, SHUT_RDWR);
      ::close(listen_fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
    }
  }

  [[nodiscard]] auto port() const -> std::uint16_t { return port_; }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd pfd{.fd = listen_fd_, .events = POLLIN, .revents = 0};
      const auto ready = ::poll(&pfd, 1, 50);
      if (ready <= 0) {
        continue;
      }
      const auto fd = ::accept(listen_fd_, nullptr, nullptr);
      if (fd < 0) {
        continue;
      }
      auto* ssl = SSL_new(ctx_);
      SSL_set_fd(ssl, fd);
      if (SSL_accept(ssl) == 1) {
        std::array<char, 2048> buffer{};
        (void)SSL_read(ssl, buffer.data(), static_cast<int>(buffer.size()));
        constexpr std::string_view response =
            "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\ntls!";
        (void)SSL_write(ssl, response.data(), static_cast<int>(response.size()));
      }
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ::close(fd);
    }
  }

  std::atomic<bool> stop_{false};
  std::uint16_t port_{0};
  int listen_fd_{-1};
  SSL_CTX* ctx_{nullptr};
  std::thread thread_;
};

void test_s3_tls_hostname_verification() {
  const auto root = TempDirectory{"s3-tls"};
  const auto ca = make_cert("cms-test-ca", nullptr, 1, nullptr);
  const auto matching = make_cert("localhost", &ca, 2, "DNS:localhost,IP:127.0.0.1");
  const auto mismatched = make_cert("wrong.example.com", &ca, 3, "DNS:wrong.example.com");
  const auto ca_path = root.path / "ca.pem";
  {
    auto* file = ::fopen(ca_path.c_str(), "wb");
    if (file != nullptr) {
      PEM_write_X509(file, ca.cert);
      ::fclose(file);
    }
  }
  const auto ref = cms::judge::wire::ObjectRef{
      .bucket = "submissions",
      .key = "run-1/solution.cpp",
      .sha256_hex = std::string(64, 'a'),
      .size_bytes = 4,
  };
  {
    auto good_server = FakeTlsS3Server{matching};
    auto reader = cms::judge::runtime::S3BundleReader{cms::judge::runtime::S3Config{
        .endpoint = "https://127.0.0.1:" + std::to_string(good_server.port()),
        .region = "us-east-1",
        .access_key_id = "test-access",
        .secret_access_key = "test-secret",
        .deadline_seconds = 5,
        .ca_file = ca_path.string(),
    }};
    const auto ok = reader.read_bundle(ref);
    expect(ok.has_value() && *ok == "tls!", "S3 TLS accepts matching IP SAN with pinned CA");
  }
  {
    auto bad_server = FakeTlsS3Server{mismatched};
    auto ip_reader = cms::judge::runtime::S3BundleReader{cms::judge::runtime::S3Config{
        .endpoint = "https://127.0.0.1:" + std::to_string(bad_server.port()),
        .region = "us-east-1",
        .access_key_id = "test-access",
        .secret_access_key = "test-secret",
        .deadline_seconds = 5,
        .ca_file = ca_path.string(),
    }};
    const auto ip_rejected = ip_reader.read_bundle(ref);
    expect(!ip_rejected.has_value() && ip_rejected.error().code == cms::ErrorCode::unavailable,
           "S3 TLS rejects mismatched cert SAN for IP literal");

    auto dns_reader = cms::judge::runtime::S3BundleReader{cms::judge::runtime::S3Config{
        .endpoint = "https://localhost:" + std::to_string(bad_server.port()),
        .region = "us-east-1",
        .access_key_id = "test-access",
        .secret_access_key = "test-secret",
        .deadline_seconds = 5,
        .ca_file = ca_path.string(),
    }};
    const auto dns_rejected = dns_reader.read_bundle(ref);
    expect(!dns_rejected.has_value() && dns_rejected.error().code == cms::ErrorCode::unavailable,
           "S3 TLS rejects mismatched cert SAN for DNS hostname via SSL_set1_host");
  }
}

auto sha256_hex_rt(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  constexpr std::string_view HEX = "0123456789abcdef";
  auto out = std::string{};
  for (const auto byte : digest) {
    out.push_back(HEX[(static_cast<unsigned>(byte) >> 4U) & 0x0FU]);
    out.push_back(HEX[byte & 0x0FU]);
  }
  return out;
}

auto tar_entry_rt(std::string_view name, std::string_view data) -> std::string {
  auto header = std::string(512, '\0');
  std::copy(name.begin(), name.end(), header.begin());
  std::copy_n("0000644\0", 8, header.begin() + 100);
  std::copy_n("0000000\0", 8, header.begin() + 108);
  std::copy_n("0000000\0", 8, header.begin() + 116);
  std::array<char, 16> size_buf{};
  std::snprintf(size_buf.data(), size_buf.size(), "%011zo", data.size());
  std::copy_n(size_buf.data(), 11, header.begin() + 124);
  std::copy_n("00000000000", 11, header.begin() + 136);
  std::fill_n(header.begin() + 148, 8, ' ');
  header[156] = '0';
  std::copy_n("ustar\0", 6, header.begin() + 257);
  std::copy_n("00", 2, header.begin() + 263);
  unsigned sum = 0;
  for (const unsigned char ch : header) {
    sum += ch;
  }
  std::array<char, 16> sum_buf{};
  std::snprintf(sum_buf.data(), sum_buf.size(), "%06o", sum);
  std::copy_n(sum_buf.data(), 6, header.begin() + 148);
  header[154] = '\0';
  header[155] = ' ';
  auto out = header;
  out.append(data);
  const auto rem = data.size() % 512U;
  if (rem != 0U) {
    out.append(512U - rem, '\0');
  }
  return out;
}

class MemoryStream final : public cms::judge::nsjail::MessageStream {
 public:
  auto next_message() -> cms::Result<std::optional<cms::judge::nsjail::StreamMessage>> override {
    return std::optional<cms::judge::nsjail::StreamMessage>{};
  }
  auto acknowledge(std::string_view) -> cms::Result<void> override {
    ++acked;
    return {};
  }
  auto extend_progress(std::string_view) -> cms::Result<void> override {
    ++heartbeats;
    return {};
  }
  auto negative_acknowledge(std::string_view, std::int64_t delay_ms) -> cms::Result<void> override {
    ++nacked;
    last_delay_ms = delay_ms;
    return {};
  }
  int acked{0};
  int nacked{0};
  int heartbeats{0};
  std::int64_t last_delay_ms{-1};
};

class MemoryBundles final : public cms::judge::nsjail::BundleReader {
 public:
  std::map<std::string, std::string> blobs;
  std::optional<cms::Error> fail;
  auto read_bundle(const cms::judge::wire::ObjectRef& ref) -> cms::Result<std::string> override {
    if (fail.has_value()) {
      return std::unexpected(*fail);
    }
    const auto found = blobs.find(ref.bucket + "/" + ref.key);
    if (found == blobs.end()) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found, "missing"));
    }
    return found->second;
  }
};

class MemoryPublisher final : public cms::judge::nsjail::EventPublisher {
 public:
  std::vector<cms::judge::nsjail::PublishedEvent> events;
  auto publish(const cms::judge::nsjail::PublishedEvent& event) -> cms::Result<void> override {
    events.push_back(event);
    return {};
  }
};

class PassingExecutor final : public cms::judge::nsjail::SandboxExecutor {
 public:
  auto execute(const cms::judge::nsjail::SandboxSpec& spec, const Tick& tick)
      -> cms::Result<cms::judge::nsjail::ProcessOutcome> override {
    (void)tick;
    {
      const auto lock = std::lock_guard{mutex};
      roles.push_back(spec.role);
      stdin_files.push_back(spec.stdin_file);
    }
    auto outcome = cms::judge::nsjail::ProcessOutcome{};
    outcome.exit_code = 0;
    outcome.time_ms = 5;
    outcome.memory_kb = 512;
    outcome.cgroup_events_summary = "max=0 oom=0 oom_kill=0";
    if (spec.role == cms::judge::nsjail::SandboxRole::compile) {
      std::filesystem::create_directories(spec.scratch_dir);
      std::ofstream{std::filesystem::path{spec.scratch_dir} / "solution"} << "bin";
    } else if (spec.role == cms::judge::nsjail::SandboxRole::run) {
      outcome.stdout_text = "42\n";
    } else {
      outcome.stderr_text = "ok";
    }
    return outcome;
  }

  std::vector<cms::judge::nsjail::SandboxRole> roles;
  std::vector<std::string> stdin_files;
  std::mutex mutex;
};

void test_roles_and_handoff() {
  const auto root = TempDirectory{"roles-handoff"};
  write_script(root.path / "nsjail", "#!/bin/sh\nexit 0\n");
  std::filesystem::create_directories(root.path / "cgroup");
  std::filesystem::create_directories(root.path / "scratch");

  const auto broker_cfg = cms::judge::runtime::load_runtime_config(env_lookup({
      {"CMS_JUDGE_ROLE", "broker"},
      {"CMS_JUDGE_CONCURRENCY", "4"},
      {"CMS_NATS_URL", "nats://u:p@nats:4222"},
      {"CMS_JUDGE_SCRATCH_ROOT", (root.path / "scratch").string()},
      {"CMS_JUDGE_ACK_WAIT_MS", "180000"},
      {"CMS_S3_ENDPOINT", "https://garage:3900"},
      {"AWS_ACCESS_KEY_ID", "access"},
      {"AWS_SECRET_ACCESS_KEY", "secret"},
  }));
  expect(broker_cfg.has_value() && broker_cfg->nats_mode.role == cms::judge::runtime::JudgeRole::broker &&
             broker_cfg->nats_mode.concurrency == 4,
         "broker role loads without nsjail, cgroup, or deploy dir");

  const auto runner_cfg = cms::judge::runtime::load_runtime_config(env_lookup({
      {"CMS_JUDGE_ROLE", "runner"},
      {"CMS_JUDGE_CONCURRENCY", "3"},
      {"CMS_JUDGE_NSJAIL_CONFIG", deploy_dir().string()},
      {"CMS_JUDGE_NSJAIL_PATH", (root.path / "nsjail").string()},
      {"CMS_JUDGE_CGROUP_ROOT", (root.path / "cgroup").string()},
      {"CMS_JUDGE_SCRATCH_ROOT", (root.path / "scratch").string()},
      {"CMS_JUDGE_ACK_WAIT_MS", "180000"},
      {"CMS_JUDGE_SANDBOX_UID", std::to_string(test_sandbox_uid())},
      {"CMS_JUDGE_SANDBOX_GID", std::to_string(test_sandbox_gid())},
  }));
  expect(runner_cfg.has_value() && runner_cfg->nats_mode.role == cms::judge::runtime::JudgeRole::runner &&
             runner_cfg->nats_mode.concurrency == 3 &&
             runner_cfg->worker.outside_uid == test_sandbox_uid() &&
             runner_cfg->worker.outside_gid == test_sandbox_gid(),
         "runner role loads without NATS or S3 credentials");

  const auto bad_cfg = cms::judge::runtime::load_runtime_config(env_lookup({
      {"CMS_JUDGE_ROLE", "invalid"},
      {"CMS_JUDGE_CONCURRENCY", "99"},
      {"CMS_JUDGE_SANDBOX_UID", "0"},
      {"CMS_S3_CA_FILE", "../bad.pem"},
  }));
  expect(!bad_cfg.has_value() &&
             bad_cfg.error().message.find("CMS_JUDGE_ROLE") != std::string::npos &&
             bad_cfg.error().message.find("CMS_JUDGE_CONCURRENCY") != std::string::npos &&
             bad_cfg.error().message.find("CMS_JUDGE_SANDBOX_UID") != std::string::npos,
         "invalid role, concurrency, and sandbox uid fail loudly");

  const auto layout =
      cms::judge::runtime::ensure_handoff_directories(root.path / "scratch" / "handoff");
  expect(layout.has_value(), "handoff directories created");
  if (layout.has_value()) {
    constexpr auto DIR_BITS = std::filesystem::perms::owner_all |
                              std::filesystem::perms::group_all | std::filesystem::perms::others_all;
    auto dirs_ok = true;
    for (const auto* path : {&layout->root, &layout->staging, &layout->inbox, &layout->processing,
                             &layout->outbox}) {
      auto error = std::error_code{};
      const auto status = std::filesystem::status(*path, error);
      dirs_ok = dirs_ok && !error && (status.permissions() & DIR_BITS) == DIR_BITS;
    }
    expect(dirs_ok, "handoff directories are writable across broker and runner uids");
  }
  if (!layout.has_value() || !runner_cfg.has_value()) {
    return;
  }

  const auto source = std::string{"int main() { return 0; }\n"};
  auto archive = tar_entry_rt("input.txt", "1\n");
  archive += tar_entry_rt("answer.txt", "42\n");
  archive.append(1024, '\0');

  auto job = cms::judge::wire::JudgeJob{};
  job.job_id = "job-handoff-1";
  job.job_kind = cms::judge::wire::JudgeJobKind::submission;
  job.submission_id = "01950000-0000-7000-8000-000000000002";
  job.run_id = "01950000-0000-7000-8000-000000000003";
  job.task_ref = {.task_id = "sum-array", .task_version = 1};
  job.task_kind = cms::judge::wire::TaskKind::batch;
  job.checker_kind = cms::judge::wire::CheckerKind::testlib;
  job.language = cms::judge::wire::LanguageId::cpp17;
  job.source_ref = {.bucket = "submissions",
                    .key = "source",
                    .sha256_hex = sha256_hex_rt(source),
                    .size_bytes = static_cast<std::int64_t>(source.size())};
  job.task_archive_ref = {.bucket = "tasks",
                          .key = "bundle.tar",
                          .sha256_hex = sha256_hex_rt(archive),
                          .size_bytes = static_cast<std::int64_t>(archive.size())};
  job.time_limit_ms = 1000;
  job.memory_used_limit_mb = 256;
  job.memory_reserved_limit_mb = 512;
  job.compile_time_limit_ms = 5000;
  job.compile_memory_limit_mb = 512;
  job.output_limit_bytes = 65536;
  job.max_binary_bytes = 1024 * 1024;
  job.request_id = "req-handoff-1";
  job.traceparent = "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01";

  const auto message = cms::judge::nsjail::StreamMessage{
      .subject = "cms.judge.jobs.submission",
      .payload = cms::judge::wire::encode_judge_job(job),
      .ack_token = "ack-h1",
      .delivery_count = 1,
  };
  {
    auto perm_job = job;
    perm_job.job_id = "job-perm";
    auto perm_message = message;
    perm_message.ack_token = "ack-perm";
    const auto staged = cms::judge::runtime::stage_handoff_job(
        *layout, perm_message, perm_job, source, archive);
    auto error = std::error_code{};
    const auto perms =
        std::filesystem::status(layout->inbox / "job-perm" / "job.pb", error).permissions();
    expect(staged.has_value() && !error &&
               (perms & std::filesystem::perms::others_read) == std::filesystem::perms::others_read,
           "handoff files are readable across broker and runner uids");
    cms::judge::runtime::cleanup_handoff_job(*layout, "job-perm");
  }
  auto stream = MemoryStream{};
  auto bundles = MemoryBundles{};
  bundles.blobs["submissions/source"] = source;
  bundles.blobs["tasks/bundle.tar"] = archive;
  auto publisher = MemoryPublisher{};
  auto executor = PassingExecutor{};
  std::atomic<bool> runner_done{false};
  auto runner_result = cms::Result<cms::judge::nsjail::WorkerRunSummary>{};

  auto runner_thread = std::thread([&]() {
    for (int attempt = 0; attempt < 200; ++attempt) {
      auto claimed = cms::judge::runtime::claim_next_handoff_job(*layout);
      if (claimed.has_value() && claimed->has_value()) {
        runner_result = cms::judge::runtime::process_claimed_handoff_job(
            *layout, **claimed, runner_cfg->worker, executor);
        runner_done.store(true);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    runner_done.store(true);
  });

  const auto broker_summary = cms::judge::runtime::run_broker_job(
      *layout, message, stream, bundles, publisher, 180'000'000'000LL, 3, 2000, 5);
  runner_thread.join();

  expect(runner_done.load() && runner_result.has_value(), "runner completed claimed handoff job");
  expect(broker_summary.has_value() && broker_summary->acknowledged &&
             !broker_summary->system_failed && broker_summary->events_published == 5 &&
             stream.acked == 1 && publisher.events.size() == 5,
         "broker published all 5 runner events and acknowledged the job");
  {
    const auto expected_stdin =
        (root.path / "scratch" / "job-handoff-1" / "task" / "input.txt").string();
    const auto lock = std::lock_guard{executor.mutex};
    expect(executor.stdin_files.size() >= 3 && executor.stdin_files[0].empty() &&
               executor.stdin_files[1] == expected_stdin && executor.stdin_files[2].empty(),
           "runner binds the staged task input.txt to the run sandbox stdin");
  }
  {
    auto owned_by_sandbox = [&](const std::filesystem::path& path) -> bool {
      struct stat info{};
      if (::stat(path.c_str(), &info) != 0) {
        return false;
      }
      return static_cast<std::uint32_t>(info.st_uid) == test_sandbox_uid() &&
             static_cast<std::uint32_t>(info.st_gid) == test_sandbox_gid();
    };
    const auto job_scratch = root.path / "scratch" / "job-handoff-1";
    expect(owned_by_sandbox(job_scratch / "student") &&
               owned_by_sandbox(job_scratch / "task") &&
               owned_by_sandbox(job_scratch / "task" / "input.txt") &&
               owned_by_sandbox(job_scratch / "task" / "answer.txt") &&
               owned_by_sandbox(job_scratch / "student" / "solution.cpp") &&
               owned_by_sandbox(job_scratch / "student" / "output.txt"),
           "handoff runner scratch and task files are owned by the mapped sandbox uid");
  }
  if (!publisher.events.empty()) {
    const auto& headers = publisher.events.back().headers;
    auto has_request_id = false;
    for (const auto& [k, v] : headers) {
      if (k == "x-request-id" && v == "req-handoff-1") {
        has_request_id = true;
      }
    }
    expect(has_request_id, "handoff preserved event headers across broker/runner boundary");
  }
  expect(!std::filesystem::exists(layout->inbox / job.job_id) &&
             !std::filesystem::exists(layout->processing / job.job_id) &&
             !std::filesystem::exists(layout->outbox / (job.job_id + ".done")),
         "broker cleaned up handoff artifacts after ack");

  auto retry_bundles = MemoryBundles{};
  retry_bundles.fail = cms::Error::make(cms::ErrorCode::unavailable, "s3 blip");
  auto retry_stream = MemoryStream{};
  auto retry_pub = MemoryPublisher{};
  const auto retried = cms::judge::runtime::run_broker_job(
      *layout, message, retry_stream, retry_bundles, retry_pub, 180'000'000'000LL, 3, 2000, 5);
  expect(retried.has_value() && retried->retried && retry_stream.nacked == 1 &&
             retry_stream.last_delay_ms == 2000 && retry_pub.events.empty(),
         "broker sends delayed -NAK for retryable S3 unavailable error");

  // Graceful-drain reclaim: unclaimed inbox job is reclaimed and -NAK(0)d; claimed job finishes.
  {
    auto drain_stream = MemoryStream{};
    auto drain_pub = MemoryPublisher{};
    const auto unclaimed = cms::judge::runtime::run_broker_job(
        *layout, message, drain_stream, bundles, drain_pub, 180'000'000'000LL, 3, 2000, 5,
        []() { return true; });
    expect(unclaimed.has_value() && unclaimed->retried && drain_stream.nacked == 1 &&
               drain_stream.last_delay_ms == 0 && !std::filesystem::exists(layout->inbox / job.job_id) &&
               !std::filesystem::exists(layout->staging / job.job_id),
           "graceful drain atomically reclaims unclaimed inbox job and sends -NAK(0)");

    auto claimed_stream = MemoryStream{};
    auto claimed_pub = MemoryPublisher{};
    std::atomic<bool> stop_now{false};
    std::atomic<bool> runner_finished{false};
    auto runner_drain = std::thread([&]() {
      for (int attempt = 0; attempt < 200; ++attempt) {
        auto claimed = cms::judge::runtime::claim_next_handoff_job(*layout);
        if (claimed.has_value() && claimed->has_value()) {
          stop_now.store(true);
          std::this_thread::sleep_for(std::chrono::milliseconds(30));
          (void)cms::judge::runtime::process_claimed_handoff_job(
              *layout, **claimed, runner_cfg->worker, executor);
          runner_finished.store(true);
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      runner_finished.store(true);
    });
    const auto drained = cms::judge::runtime::run_broker_job(
        *layout, message, claimed_stream, bundles, claimed_pub, 180'000'000'000LL, 3, 2000, 5,
        [&stop_now]() { return stop_now.load(); });
    runner_drain.join();
    expect(runner_finished.load() && drained.has_value() && drained->acknowledged &&
               !drained->retried && claimed_stream.acked == 1 && claimed_stream.nacked == 0 &&
               claimed_pub.events.size() == 5,
           "graceful drain lets already-claimed processing job finish and +ACKs");
  }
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
  expect(stream.negative_acknowledge(ack2, 2500).has_value(),
         "delayed -NAK is written");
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
  expect(wait_until([&server] { return server.published_count() >= 8; }),
         "all stream protocol writes reached the fake NATS server");
  auto create_seen = false;
  auto ack_seen = false;
  auto wpi_seen = false;
  auto nak_seen = false;
  auto delayed_nak_seen = false;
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
    if (entry.subject == ack2 && entry.payload == "-NAK {\"delay\":2500000000}") {
      delayed_nak_seen = true;
    }
  }
  expect(create_seen, "durable consumer create request carries ack_wait 180000");
  expect(ack_seen, "stream sends explicit +ACK to the reply subject");
  expect(wpi_seen, "stream sends +WPI heartbeats to the reply subject");
  expect(nak_seen, "stream sends -NAK for a malformed job message");
  expect(delayed_nak_seen, "stream sends delayed -NAK payload with nanosecond delay");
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

void test_nats_tls_runtime_config() {
  const auto root = TempDirectory{"nats-tls-config"};
  const auto ca_path = root.path / "ca.crt";
  const auto cert_path = root.path / "tls.crt";
  const auto key_path = root.path / "tls.key";
  {
    std::ofstream{ca_path} << "ca";
    std::ofstream{cert_path} << "cert";
    std::ofstream{key_path} << "key";
  }
  auto base = std::map<std::string, std::string>{
      {"CMS_JUDGE_ROLE", "broker"},
      {"CMS_NATS_URL", "tls://nats:4222"},
      {"CMS_JUDGE_SCRATCH_ROOT", (root.path / "scratch").string()},
      {"CMS_JUDGE_ACK_WAIT_MS", "180000"},
      {"CMS_S3_ENDPOINT", "http://garage:3900"},
      {"AWS_ACCESS_KEY_ID", "access"},
      {"AWS_SECRET_ACCESS_KEY", "secret"},
      {"CMS_MTLS_CA_FILE", ca_path.string()},
      {"CMS_MTLS_CERT_FILE", cert_path.string()},
      {"CMS_MTLS_KEY_FILE", key_path.string()},
  };
  const auto tls_config = cms::judge::runtime::load_runtime_config(env_lookup(base));
  expect(tls_config.has_value() && tls_config->nats_mode.nats.tls &&
             tls_config->nats_mode.nats.ca_file == ca_path.string() &&
             tls_config->nats_mode.nats.cert_file == cert_path.string() &&
             tls_config->nats_mode.nats.key_file == key_path.string(),
         "tls runtime config loads the mTLS CA, cert and key");

  auto fallback = base;
  fallback.erase("CMS_MTLS_CA_FILE");
  fallback["CMS_NATS_CA_FILE"] = ca_path.string();
  const auto fallback_config = cms::judge::runtime::load_runtime_config(env_lookup(fallback));
  expect(fallback_config.has_value() && fallback_config->nats_mode.nats.ca_file == ca_path.string(),
         "CMS_NATS_CA_FILE is the CA fallback");

  auto missing = base;
  missing.erase("CMS_MTLS_CA_FILE");
  missing.erase("CMS_MTLS_CERT_FILE");
  missing.erase("CMS_MTLS_KEY_FILE");
  const auto missing_config = cms::judge::runtime::load_runtime_config(env_lookup(missing));
  expect(!missing_config.has_value() &&
             missing_config.error().message.find("CMS_MTLS_CA_FILE") != std::string::npos &&
             missing_config.error().message.find("CMS_MTLS_CERT_FILE") != std::string::npos &&
             missing_config.error().message.find("CMS_MTLS_KEY_FILE") != std::string::npos,
         "tls runtime config names every missing certificate key");
}

void test_nats_tls_stream() {
  const auto root = TempDirectory{"nats-tls"};
  const auto ca = make_cert("cms-test-ca", nullptr, 10, nullptr);
  const auto server_leaf = make_cert("localhost", &ca, 11, "DNS:localhost,IP:127.0.0.1");
  const auto client_leaf = make_cert("cms-judge", &ca, 12, "DNS:cms-judge");
  const auto ca_path = root.path / "ca.pem";
  const auto cert_path = root.path / "client.pem";
  const auto key_path = root.path / "client.key";
  write_pem_cert(ca_path, ca.cert);
  write_pem_cert(cert_path, client_leaf.cert);
  write_pem_key(key_path, client_leaf.key);
  auto* ctx = make_nats_server_ctx(server_leaf, ca);
  expect(ctx != nullptr, "fake NATS TLS server context builds");
  if (ctx == nullptr) {
    return;
  }
  {
    auto server = FakeNatsServer{ctx};
    auto parsed = cms::judge::runtime::parse_nats_url(server.tls_url(), "cms-judge");
    expect(parsed.has_value() && parsed->tls, "tls URL parses for the fake server");
    auto config = parsed.has_value() ? *parsed : cms::judge::runtime::NatsConfig{};
    config.ca_file = ca_path.string();
    config.cert_file = cert_path.string();
    config.key_file = key_path.string();
    auto options = cms::judge::runtime::JudgeJobConsumerOptions{};
    options.pull_expires_ms = 200;
    auto stream = cms::judge::runtime::JetStreamJobStream{config, options};
    expect(stream.connect().has_value(), "judge job stream connects over mTLS NATS");
    expect(server.connect_line().find("\"tls_required\":true") != std::string::npos,
           "TLS CONNECT sets tls_required true");
    const auto ack = std::string{"$JS.ACK.CMS_JUDGE_JOBS.judge-workers.1.1.1.1700000000000000000.0"};
    server.enqueue_delivery({.subject = "cms.judge.jobs.submission",
                             .reply = ack,
                             .payload = "tls-job",
                             .headers = valid_job_headers("msg-tls", "req-tls")});
    const auto message = stream.next_message();
    expect(message.has_value() && message->has_value() &&
               payload_string((*message)->payload) == "tls-job",
           "TLS stream pulls a job payload");
    if (message.has_value() && message->has_value()) {
      expect(stream.acknowledge((*message)->ack_token).has_value(),
             "TLS stream acknowledges over TLS");
    }
  }
  {
    const auto rogue_ca = make_cert("rogue-ca", nullptr, 20, nullptr);
    const auto rogue_leaf = make_cert("cms-judge", &rogue_ca, 21, "DNS:cms-judge");
    const auto rogue_cert = root.path / "rogue.pem";
    const auto rogue_key = root.path / "rogue.key";
    write_pem_cert(rogue_cert, rogue_leaf.cert);
    write_pem_key(rogue_key, rogue_leaf.key);
    auto server = FakeNatsServer{ctx};
    auto parsed = cms::judge::runtime::parse_nats_url(server.tls_url(), "cms-judge");
    auto config = parsed.has_value() ? *parsed : cms::judge::runtime::NatsConfig{};
    config.ca_file = ca_path.string();
    config.cert_file = rogue_cert.string();
    config.key_file = rogue_key.string();
    auto options = cms::judge::runtime::JudgeJobConsumerOptions{};
    options.pull_expires_ms = 200;
    auto stream = cms::judge::runtime::JetStreamJobStream{config, options};
    expect(!stream.connect().has_value(), "NATS server rejects a client cert from another CA");
  }
  SSL_CTX_free(ctx);
}

}  // namespace

int main() {
  std::signal(SIGPIPE, SIG_IGN);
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
    test_s3_tls_hostname_verification();
    test_roles_and_handoff();
    test_nats_stream();
    test_nats_publisher();
    test_nats_tls_runtime_config();
    test_nats_tls_stream();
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
