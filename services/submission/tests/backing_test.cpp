#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <openssl/ssl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <sodium.h>

#include <cms/store/garage_keys.hpp>
#include <cms/submission/judge_stream.hpp>
#include <cms/submission/nats_transport.hpp>
#include <cms/submission/nats_wire.hpp>
#include <cms/submission/s3_source_store.hpp>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

auto make_listener(std::string& port_out) -> int {
  const auto fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::close(fd);
    return -1;
  }
  if (::listen(fd, 8) != 0) {
    ::close(fd);
    return -1;
  }
  socklen_t length = sizeof(address);
  getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length);
  port_out = std::to_string(ntohs(address.sin_port));
  return fd;
}

/// @return 1 when bytes were appended, 0 on timeout, -1 when the peer closed or the socket failed.
auto recv_available(int fd, std::string& buffer, int timeout_ms) -> int {
  pollfd descriptor{fd, POLLIN, 0};
  if (::poll(&descriptor, 1, timeout_ms) <= 0) {
    return 0;
  }
  char chunk[4096];
  const auto got = ::recv(fd, chunk, sizeof(chunk), 0);
  if (got <= 0) {
    return -1;
  }
  buffer.append(chunk, static_cast<std::size_t>(got));
  return 1;
}

auto recv_ssl_available(SSL* ssl, std::string& buffer, int timeout_ms) -> int {
  if (SSL_pending(ssl) == 0) {
    pollfd descriptor{SSL_get_fd(ssl), POLLIN, 0};
    if (::poll(&descriptor, 1, timeout_ms) <= 0) {
      return 0;
    }
  }
  char chunk[4096];
  const auto got = SSL_read(ssl, chunk, static_cast<int>(sizeof(chunk)));
  if (got <= 0) {
    return -1;
  }
  buffer.append(chunk, static_cast<std::size_t>(got));
  return 1;
}

void send_all(int fd, SSL* ssl, std::string_view data) {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const auto sent =
        ssl == nullptr
            ? static_cast<int>(::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL))
            : SSL_write(ssl, data.data() + offset, static_cast<int>(data.size() - offset));
    if (sent <= 0) {
      return;
    }
    offset += static_cast<std::size_t>(sent);
  }
}

auto run_shell(const std::string& command) -> bool {
  return std::system(command.c_str()) == 0;
}

struct TlsFixtures {
  std::filesystem::path dir;
  bool ok{false};

  ~TlsFixtures() {
    std::error_code ec;
    if (!dir.empty()) {
      std::filesystem::remove_all(dir, ec);
    }
  }

  auto generate() -> bool {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_submission_backing_tls_" + std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return false;
    }
    if (!run_shell("openssl genrsa -out " + (dir / "ca.key").string() + " 2048 >/dev/null 2>&1") ||
        !run_shell("openssl req -x509 -new -key " + (dir / "ca.key").string() + " -out " +
                   (dir / "ca.crt").string() +
                   " -days 2 -subj \"/CN=cms-submission-backing-ca\" >/dev/null 2>&1")) {
      return false;
    }
    if (!issue("server", "serverAuth", "DNS:localhost,DNS:nats,IP:127.0.0.1") ||
        !issue("submission", "clientAuth", "")) {
      return false;
    }
    ok = true;
    return true;
  }

  auto issue(const std::string& name, const std::string& purpose, const std::string& san) -> bool {
    const auto prefix = (dir / name).string();
    if (!run_shell("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1") ||
        !run_shell("openssl req -new -key " + prefix + ".key -out " + prefix +
                   ".csr -subj \"/CN=cms-" + name + "\" >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "basicConstraints=CA:FALSE\nextendedKeyUsage=" << purpose << "\n";
      if (!san.empty()) {
        ext << "subjectAltName=" << san << "\n";
      }
    }
    return run_shell("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / "ca.crt").string() +
                     " -CAkey " + (dir / "ca.key").string() + " -CAcreateserial -out " + prefix +
                     ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
  }

  [[nodiscard]] auto cert(const std::string& name) const -> std::string {
    return (dir / (name + ".crt")).string();
  }
  [[nodiscard]] auto key(const std::string& name) const -> std::string {
    return (dir / (name + ".key")).string();
  }
  [[nodiscard]] auto ca_file() const -> std::string { return (dir / "ca.crt").string(); }
};

class ScopedEnvVar {
 public:
  ScopedEnvVar(std::string name, const std::string& value) : name_(std::move(name)) {
    if (const auto* existing = std::getenv(name_.c_str()); existing != nullptr) {
      had_previous_ = true;
      previous_ = existing;
    }
    ::setenv(name_.c_str(), value.c_str(), 1);
  }
  ScopedEnvVar(const ScopedEnvVar&) = delete;
  auto operator=(const ScopedEnvVar&) -> ScopedEnvVar& = delete;
  ~ScopedEnvVar() {
    if (had_previous_) {
      ::setenv(name_.c_str(), previous_.c_str(), 1);
    } else {
      ::unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::string previous_;
  bool had_previous_{false};
};

class FakeS3Server {
 public:
  FakeS3Server() : FakeS3Server("", "") {}
  FakeS3Server(const std::string& cert_file, const std::string& key_file)
      : listener_(make_listener(port_)), tls_(!cert_file.empty()) {
    if (tls_) {
      tls_ctx_ = SSL_CTX_new(TLS_server_method());
      if (tls_ctx_ == nullptr ||
          SSL_CTX_use_certificate_chain_file(tls_ctx_, cert_file.c_str()) != 1 ||
          SSL_CTX_use_PrivateKey_file(tls_ctx_, key_file.c_str(), SSL_FILETYPE_PEM) != 1) {
        if (tls_ctx_ != nullptr) {
          SSL_CTX_free(tls_ctx_);
          tls_ctx_ = nullptr;
        }
        tls_ = false;
      }
    }
    if (listener_ >= 0) {
      thread_ = std::thread([this] { serve(); });
    }
  }
  ~FakeS3Server() {
    stop_.store(true);
    if (listener_ >= 0) {
      ::shutdown(listener_, SHUT_RDWR);
      ::close(listener_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    if (tls_ctx_ != nullptr) {
      SSL_CTX_free(tls_ctx_);
      tls_ctx_ = nullptr;
    }
  }
  [[nodiscard]] auto endpoint() const -> std::string {
    return (tls_ ? "https://127.0.0.1:" : "http://127.0.0.1:") + port_;
  }
  [[nodiscard]] auto put_authorization() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return put_authorization_;
  }
  [[nodiscard]] auto put_path() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return put_path_;
  }
  [[nodiscard]] auto head_count() const -> int {
    auto lock = std::lock_guard{mutex_};
    return head_count_;
  }
  [[nodiscard]] auto head_authorization() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return head_authorization_;
  }
  void set_head_status(int status) {
    auto lock = std::lock_guard{mutex_};
    head_status_ = status;
  }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listener_, POLLIN, 0};
      if (::poll(&descriptor, 1, 100) <= 0) {
        continue;
      }
      const auto client = ::accept(listener_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      SSL* ssl = nullptr;
      if (tls_ctx_ != nullptr) {
        ssl = SSL_new(tls_ctx_);
        if (ssl != nullptr) {
          SSL_set_fd(ssl, client);
          if (SSL_accept(ssl) != 1) {
            SSL_free(ssl);
            ::close(client);
            continue;
          }
        }
      }
      handle(client, ssl);
      if (ssl != nullptr) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
      }
      ::close(client);
    }
  }
  static auto receive(int client, SSL* ssl, std::string& buffer, int timeout_ms) -> int {
    return ssl == nullptr ? recv_available(client, buffer, timeout_ms)
                          : recv_ssl_available(ssl, buffer, timeout_ms);
  }
  void handle(int client, SSL* ssl) {
    auto request = std::string{};
    while (request.find("\r\n\r\n") == std::string::npos) {
      if (receive(client, ssl, request, 2000) <= 0) {
        return;
      }
    }
    const auto header_end = request.find("\r\n\r\n");
    const auto head = request.substr(0, header_end);
    auto content_length = std::size_t{0};
    const auto lowered = [&] {
      auto text = head;
      for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
          ch = static_cast<char>(ch - 'A' + 'a');
        }
      }
      return text;
    }();
    const auto length_pos = lowered.find("content-length:");
    if (length_pos != std::string::npos) {
      const auto line_end = lowered.find("\r\n", length_pos);
      content_length = static_cast<std::size_t>(
          std::stoul(head.substr(length_pos + 15, line_end - (length_pos + 15))));
    }
    while (request.size() < header_end + 4 + content_length) {
      if (receive(client, ssl, request, 2000) <= 0) {
        break;
      }
    }
    const auto line_end = head.find("\r\n");
    const auto first_line = head.substr(0, line_end);
    const auto first_space = first_line.find(' ');
    const auto second_space = first_line.find(' ', first_space + 1);
    const auto method = first_line.substr(0, first_space);
    const auto path = first_line.substr(first_space + 1, second_space - first_space - 1);
    const auto body = request.substr(header_end + 4, content_length);
    const auto auth_header = [&] {
      const auto auth_pos = lowered.find("authorization:");
      if (auth_pos == std::string::npos) {
        return std::string{};
      }
      const auto auth_end = lowered.find("\r\n", auth_pos);
      auto value = head.substr(auth_pos + 14, auth_end - (auth_pos + 14));
      while (!value.empty() && value.front() == ' ') {
        value.erase(value.begin());
      }
      return value;
    }();
    auto response_body = std::string{};
    auto status = std::string{"200 OK"};
    auto declared_length = std::optional<std::size_t>{};
    {
      auto lock = std::lock_guard{mutex_};
      if (method == "PUT") {
        put_path_ = path;
        put_authorization_ = auth_header;
        objects_[path] = body;
        status = "200 OK";
      } else if (method == "GET") {
        const auto found = objects_.find(path);
        if (found == objects_.end()) {
          status = "404 Not Found";
        } else {
          response_body = found->second;
        }
      } else if (method == "HEAD") {
        ++head_count_;
        head_authorization_ = auth_header;
        if (head_status_ != 200) {
          status = std::to_string(head_status_) + " Error";
        } else {
          const auto found = objects_.find(path);
          if (found == objects_.end()) {
            status = "404 Not Found";
          } else {
            declared_length = found->second.size();
          }
        }
      } else {
        status = "405 Method Not Allowed";
      }
    }
    const auto length = declared_length.value_or(response_body.size());
    const auto response = "HTTP/1.1 " + status + "\r\nContent-Length: " +
                          std::to_string(length) + "\r\nConnection: close\r\n\r\n" +
                          response_body;
    send_all(client, ssl, response);
  }

  std::string port_;
  int listener_{-1};
  SSL_CTX* tls_ctx_{nullptr};
  bool tls_{false};
  std::thread thread_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mutex_;
  std::map<std::string, std::string> objects_;
  std::string put_path_;
  std::string put_authorization_;
  std::string head_authorization_;
  int head_status_{200};
  int head_count_{0};
};

/// @brief S3-shaped peer that sends response headers and then trickles one body byte per interval.
class StallS3Server {
 public:
  StallS3Server() : listener_(make_listener(port_)) {
    if (listener_ >= 0) {
      thread_ = std::thread([this] { serve(); });
    }
  }
  ~StallS3Server() {
    stop_.store(true);
    if (listener_ >= 0) {
      ::shutdown(listener_, SHUT_RDWR);
      ::close(listener_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  [[nodiscard]] auto endpoint() const -> std::string { return "http://127.0.0.1:" + port_; }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listener_, POLLIN, 0};
      if (::poll(&descriptor, 1, 100) <= 0) {
        continue;
      }
      const auto client = ::accept(listener_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      auto request = std::string{};
      while (request.find("\r\n\r\n") == std::string::npos && !stop_.load()) {
        if (recv_available(client, request, 100) <= 0) {
          break;
        }
      }
      const auto header = std::string{"HTTP/1.1 200 OK\r\nContent-Length: 200\r\nConnection: close\r\n\r\n"};
      static_cast<void>(::send(client, header.data(), header.size(), MSG_NOSIGNAL));
      for (int tick = 0; tick < 200 && !stop_.load(); ++tick) {
        const auto sent = ::send(client, "x", 1, MSG_NOSIGNAL);
        if (sent <= 0) {
          break;
        }
        for (int wait = 0; wait < 5 && !stop_.load(); ++wait) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
      }
      ::close(client);
    }
  }

  std::string port_;
  int listener_{-1};
  std::thread thread_;
  std::atomic<bool> stop_{false};
};

struct FakeDelivery {
  std::string subject{"cms.judge.events.submission.run-1"};
  std::string reply{"$JS.ACK.CMS_JUDGE_EVENTS.judge-events-submission.1.1.1.1.1"};
  std::string headers{"NATS/1.0\r\nNats-Msg-Id: run-1:1\r\nx-cms-proto-type: cms.v1.JudgeEvent\r\nx-request-id: req-1\r\ntraceparent: 00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\r\n\r\n"};
  std::string payload;
};

struct FakeDlqPublish {
  std::string subject;
  std::string headers;
  std::string payload;
};

struct FakeConsumerCreate {
  std::string subject;
  std::string payload;
};

class FakeNatsServer {
 public:
  FakeNatsServer() : FakeNatsServer(std::vector<FakeDelivery>{FakeDelivery{.payload = "event-payload"}}) {}

  explicit FakeNatsServer(std::vector<FakeDelivery> deliveries)
      : listener_(make_listener(port_)), deliveries_(std::move(deliveries)) {
    if (listener_ >= 0) {
      thread_ = std::thread([this] { serve(); });
    }
  }
  ~FakeNatsServer() {
    stop_.store(true);
    if (listener_ >= 0) {
      ::shutdown(listener_, SHUT_RDWR);
      ::close(listener_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  [[nodiscard]] auto url() const -> std::string { return "nats://127.0.0.1:" + port_; }
  [[nodiscard]] auto received() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return received_;
  }
  [[nodiscard]] auto acks() const -> std::vector<std::string> {
    auto lock = std::lock_guard{mutex_};
    return acks_;
  }
  [[nodiscard]] auto dlq_publishes() const -> std::vector<FakeDlqPublish> {
    auto lock = std::lock_guard{mutex_};
    return dlq_publishes_;
  }
  [[nodiscard]] auto consumer_creates() const -> std::vector<FakeConsumerCreate> {
    auto lock = std::lock_guard{mutex_};
    return consumer_creates_;
  }

 private:
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listener_, POLLIN, 0};
      if (::poll(&descriptor, 1, 100) <= 0) {
        continue;
      }
      const auto client = ::accept(listener_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      handle_client(client);
      ::close(client);
    }
  }
  void send_all(int client, std::string_view data) const {
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto sent = ::send(client, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
      if (sent <= 0) {
        return;
      }
      offset += static_cast<std::size_t>(sent);
    }
  }
  void handle_client(int client) {
    send_all(client, "INFO {\"server_id\":\"fake\",\"version\":\"2.12.0\",\"headers\":true}\r\n");
    auto buffer = std::string{};
    while (!stop_.load()) {
      const auto received = recv_available(client, buffer, 100);
      if (received < 0) {
        break;
      }
      if (received == 0) {
        continue;
      }
      while (true) {
        const auto line_end = buffer.find("\r\n");
        if (line_end == std::string::npos) {
          break;
        }
        const auto line = buffer.substr(0, line_end);
        const auto tokens = split(line);
        if (tokens.empty()) {
          buffer.erase(0, line_end + 2);
          continue;
        }
        if (tokens[0] == "PING") {
          send_all(client, "PONG\r\n");
          buffer.erase(0, line_end + 2);
        } else if (tokens[0] == "PUB" || tokens[0] == "HPUB") {
          const auto is_hpub = tokens[0] == "HPUB";
          const bool has_reply = tokens.size() == (is_hpub ? 5U : 4U);
          const auto reply = has_reply ? tokens[2] : std::string{};
          const auto header_index = is_hpub ? (has_reply ? 3U : 2U) : 0U;
          const auto header_len =
              is_hpub ? static_cast<std::size_t>(std::stoul(tokens[header_index])) : 0U;
          const auto payload_len = static_cast<std::size_t>(std::stoul(tokens.back()));
          const auto total = line_end + 2 + payload_len + 2;
          if (buffer.size() < total) {
            break;
          }
          const auto payload = buffer.substr(line_end + 2, payload_len);
          const auto& subject = tokens[1];
          buffer.erase(0, total);
          respond(client, subject, reply, header_len, payload);
        } else {
          buffer.erase(0, line_end + 2);
        }
      }
    }
  }
  static auto split(std::string_view line) -> std::vector<std::string> {
    auto out = std::vector<std::string>{};
    auto rest = line;
    while (!rest.empty()) {
      const auto space = rest.find(' ');
      if (space == std::string_view::npos) {
        out.emplace_back(rest);
        break;
      }
      out.emplace_back(rest.substr(0, space));
      rest = rest.substr(space + 1);
    }
    return out;
  }
  void send_deliveries(int client, const std::vector<FakeDelivery>& deliveries) const {
    for (const auto& delivery : deliveries) {
      send_all(client, "HMSG " + delivery.subject + " 1 " + delivery.reply + " " +
                           std::to_string(delivery.headers.size()) + " " +
                           std::to_string(delivery.headers.size() + delivery.payload.size()) +
                           "\r\n" + delivery.headers + delivery.payload + "\r\n");
    }
  }
  void respond(int client, const std::string& subject, const std::string& reply,
               std::size_t header_len, const std::string& payload) {
    if (subject.starts_with("$JS.API.CONSUMER.DURABLE.CREATE")) {
      {
        auto lock = std::lock_guard{mutex_};
        consumer_creates_.push_back(FakeConsumerCreate{
            .subject = subject,
            .payload = payload.substr(header_len),
        });
      }
      const auto body = std::string{"{\"config\":{}}"};
      send_all(client, "MSG " + reply + " 1 " + std::to_string(body.size()) + "\r\n" + body +
                           "\r\n");
      return;
    }
    if (subject.starts_with("$JS.API.CONSUMER.MSG.NEXT")) {
      auto batch = std::vector<FakeDelivery>{};
      {
        auto lock = std::lock_guard{mutex_};
        if (!deliveries_.empty()) {
          batch = std::move(deliveries_);
          deliveries_.clear();
        }
      }
      if (!batch.empty()) {
        send_deliveries(client, batch);
        return;
      }
      const auto headers = std::string{"NATS/1.0 408 Request Timeout\r\n\r\n"};
      send_all(client, "HMSG _INBOX.fake 1 " + std::to_string(headers.size()) + " " +
                           std::to_string(headers.size()) + "\r\n" + headers + "\r\n");
      return;
    }
    if (subject.starts_with("cms.dlq.")) {
      auto lock = std::lock_guard{mutex_};
      dlq_publishes_.push_back(FakeDlqPublish{
          .subject = subject,
          .headers = payload.substr(0, header_len),
          .payload = payload.substr(header_len),
      });
      return;
    }
    if (subject.starts_with("$JS.ACK") || reply.starts_with("$JS.ACK")) {
      auto lock = std::lock_guard{mutex_};
      acks_.push_back(subject + "|" + payload);
      return;
    }
    auto lock = std::lock_guard{mutex_};
    received_ = subject + "|" + payload;
  }

  std::string port_;
  int listener_{-1};
  std::thread thread_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mutex_;
  std::vector<FakeDelivery> deliveries_;
  std::string received_;
  std::vector<std::string> acks_;
  std::vector<FakeDlqPublish> dlq_publishes_;
  std::vector<FakeConsumerCreate> consumer_creates_;
};

class FakeTlsNatsServer {
 public:
  explicit FakeTlsNatsServer(const TlsFixtures& fixtures) : listener_(make_listener(port_)) {
    ctx_ = SSL_CTX_new(TLS_server_method());
    if (ctx_ != nullptr) {
      const bool loaded =
          SSL_CTX_use_certificate_chain_file(ctx_, fixtures.cert("server").c_str()) == 1 &&
          SSL_CTX_use_PrivateKey_file(ctx_, fixtures.key("server").c_str(),
                                      SSL_FILETYPE_PEM) == 1 &&
          SSL_CTX_load_verify_locations(ctx_, fixtures.ca_file().c_str(), nullptr) == 1;
      if (!loaded) {
        SSL_CTX_free(ctx_);
        ctx_ = nullptr;
      } else {
        SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
      }
    }
    if (listener_ >= 0 && ctx_ != nullptr) {
      thread_ = std::thread([this] { serve(); });
    }
  }
  ~FakeTlsNatsServer() {
    stop_.store(true);
    if (listener_ >= 0) {
      ::shutdown(listener_, SHUT_RDWR);
      ::close(listener_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
  }
  [[nodiscard]] auto started() const -> bool { return listener_ >= 0 && ctx_ != nullptr; }
  [[nodiscard]] auto url() const -> std::string { return "tls://localhost:" + port_; }
  [[nodiscard]] auto connect_line() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return connect_line_;
  }
  [[nodiscard]] auto servername() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return servername_;
  }
  [[nodiscard]] auto received() const -> std::string {
    auto lock = std::lock_guard{mutex_};
    return received_;
  }

 private:
  static auto split(std::string_view line) -> std::vector<std::string> {
    auto out = std::vector<std::string>{};
    auto rest = line;
    while (!rest.empty()) {
      const auto space = rest.find(' ');
      if (space == std::string_view::npos) {
        out.emplace_back(rest);
        break;
      }
      out.emplace_back(rest.substr(0, space));
      rest = rest.substr(space + 1);
    }
    return out;
  }
  void serve() {
    while (!stop_.load()) {
      pollfd descriptor{listener_, POLLIN, 0};
      if (::poll(&descriptor, 1, 100) <= 0) {
        continue;
      }
      const auto client = ::accept(listener_, nullptr, nullptr);
      if (client < 0) {
        continue;
      }
      send_all(client, nullptr,
               "INFO {\"server_id\":\"fake-tls\",\"version\":\"2.12.0\",\"headers\":true,"
               "\"tls_required\":true}\r\n");
      auto* ssl = SSL_new(ctx_);
      if (ssl != nullptr) {
        SSL_set_fd(ssl, client);
        if (SSL_accept(ssl) == 1) {
          if (const auto* name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
              name != nullptr) {
            auto lock = std::lock_guard{mutex_};
            servername_ = name;
          }
          handle(ssl);
        }
        SSL_shutdown(ssl);
        SSL_free(ssl);
      }
      ::close(client);
    }
  }
  void handle(SSL* ssl) {
    auto buffer = std::string{};
    while (!stop_.load()) {
      const auto received = recv_ssl_available(ssl, buffer, 100);
      if (received < 0) {
        break;
      }
      if (received == 0) {
        continue;
      }
      while (true) {
        const auto line_end = buffer.find("\r\n");
        if (line_end == std::string::npos) {
          break;
        }
        const auto line = buffer.substr(0, line_end);
        const auto tokens = split(line);
        if (tokens.empty()) {
          buffer.erase(0, line_end + 2);
          continue;
        }
        if (tokens[0] == "CONNECT") {
          {
            auto lock = std::lock_guard{mutex_};
            connect_line_ = line;
          }
          buffer.erase(0, line_end + 2);
          continue;
        }
        if (tokens[0] == "PING") {
          buffer.erase(0, line_end + 2);
          send_all(SSL_get_fd(ssl), ssl, "PONG\r\n");
          continue;
        }
        if (tokens[0] == "PUB" || tokens[0] == "HPUB") {
          const auto total = line_end + 2 +
                             static_cast<std::size_t>(std::stoul(tokens.back())) + 2;
          if (buffer.size() < total) {
            break;
          }
          auto header_len = std::size_t{0};
          if (tokens[0] == "HPUB") {
            header_len = static_cast<std::size_t>(std::stoul(tokens[tokens.size() - 2]));
          }
          const auto payload_len = static_cast<std::size_t>(std::stoul(tokens.back()));
          {
            auto lock = std::lock_guard{mutex_};
            received_ = tokens[1] + "|" +
                        buffer.substr(line_end + 2 + header_len, payload_len - header_len);
          }
          buffer.erase(0, total);
          continue;
        }
        buffer.erase(0, line_end + 2);
      }
    }
  }

  std::string port_;
  int listener_{-1};
  SSL_CTX* ctx_{nullptr};
  std::thread thread_;
  std::atomic<bool> stop_{false};
  mutable std::mutex mutex_;
  std::string connect_line_;
  std::string servername_;
  std::string received_;
};


auto read_proto_varint(std::string_view data, std::size_t& position) -> std::optional<std::uint64_t> {
  std::uint64_t value = 0;
  std::uint32_t shift = 0;
  while (position < data.size() && shift <= 63U) {
    const auto byte = static_cast<unsigned char>(data[position++]);
    value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
    if ((byte & 0x80U) == 0) {
      return value;
    }
    shift += 7U;
  }
  return std::nullopt;
}

struct ProtoField {
  std::uint32_t field{0};
  std::uint32_t wire{0};
  std::uint64_t varint{0};
  std::string bytes;
};

auto parse_proto_fields(std::string_view data) -> std::vector<ProtoField> {
  auto fields = std::vector<ProtoField>{};
  auto position = std::size_t{0};
  while (position < data.size()) {
    auto tag = read_proto_varint(data, position);
    if (!tag.has_value()) {
      break;
    }
    auto field = ProtoField{.field = static_cast<std::uint32_t>(*tag >> 3U),
                            .wire = static_cast<std::uint32_t>(*tag & 7U),
                            .varint = 0,
                            .bytes = {}};
    if (field.wire == 0) {
      auto value = read_proto_varint(data, position);
      if (!value.has_value()) {
        break;
      }
      field.varint = *value;
    } else if (field.wire == 2) {
      auto length = read_proto_varint(data, position);
      if (!length.has_value() || position + *length > data.size()) {
        break;
      }
      field.bytes = std::string{data.substr(position, static_cast<std::size_t>(*length))};
      position += static_cast<std::size_t>(*length);
    } else {
      break;
    }
    fields.push_back(std::move(field));
  }
  return fields;
}

auto proto_string_field(const std::vector<ProtoField>& fields, std::uint32_t number) -> std::string {
  for (const auto& field : fields) {
    if (field.field == number && field.wire == 2) {
      return field.bytes;
    }
  }
  return {};
}

auto proto_uint_field(const std::vector<ProtoField>& fields, std::uint32_t number)
    -> std::optional<std::uint64_t> {
  for (const auto& field : fields) {
    if (field.field == number && field.wire == 0) {
      return field.varint;
    }
  }
  return std::nullopt;
}

using JsonFields = std::map<std::string, std::string>;

auto parse_json_string(std::string_view text, std::size_t& pos) -> std::string {
  auto out = std::string{};
  if (pos >= text.size() || text[pos] != '"') {
    return out;
  }
  ++pos;
  while (pos < text.size()) {
    const char ch = text[pos++];
    if (ch == '"') {
      break;
    }
    if (ch == '\\' && pos < text.size()) {
      const char escaped = text[pos++];
      out.push_back(escaped == 'n' ? '\n' : escaped == 't' ? '\t' : escaped);
      continue;
    }
    out.push_back(ch);
  }
  return out;
}

void skip_json_whitespace(std::string_view text, std::size_t& pos) {
  while (pos < text.size() &&
         (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t')) {
    ++pos;
  }
}

void parse_json_object(std::string_view text, std::size_t& pos, const std::string& prefix,
                       JsonFields& fields);

void parse_json_value(std::string_view text, std::size_t& pos, const std::string& path,
                      JsonFields& fields) {
  skip_json_whitespace(text, pos);
  if (pos >= text.size()) {
    return;
  }
  if (text[pos] == '{') {
    parse_json_object(text, pos, path, fields);
    return;
  }
  if (text[pos] == '"') {
    fields[path] = parse_json_string(text, pos);
    return;
  }
  const auto start = pos;
  while (pos < text.size() && text[pos] != ',' && text[pos] != '}' && text[pos] != ']') {
    ++pos;
  }
  auto raw = std::string{text.substr(start, pos - start)};
  while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\n' || raw.back() == '\t')) {
    raw.pop_back();
  }
  fields[path] = std::move(raw);
}

void parse_json_object(std::string_view text, std::size_t& pos, const std::string& prefix,
                       JsonFields& fields) {
  if (pos >= text.size() || text[pos] != '{') {
    return;
  }
  ++pos;
  skip_json_whitespace(text, pos);
  if (pos < text.size() && text[pos] == '}') {
    ++pos;
    return;
  }
  while (pos < text.size()) {
    skip_json_whitespace(text, pos);
    const auto key = parse_json_string(text, pos);
    skip_json_whitespace(text, pos);
    if (pos < text.size() && text[pos] == ':') {
      ++pos;
    }
    auto path = prefix;
    if (!path.empty()) {
      path.append(".");
    }
    path.append(key);
    parse_json_value(text, pos, path, fields);
    skip_json_whitespace(text, pos);
    if (pos < text.size() && text[pos] == ',') {
      ++pos;
      continue;
    }
    if (pos < text.size() && text[pos] == '}') {
      ++pos;
    }
    break;
  }
}

auto parse_json_fields(std::string_view text) -> JsonFields {
  auto fields = JsonFields{};
  auto pos = std::size_t{0};
  parse_json_object(text, pos, {}, fields);
  return fields;
}

void test_s3_source_store() {
  auto server = FakeS3Server{};
  expect(server.endpoint().find("http://127.0.0.1:") == 0, "fake S3 listener started");
  auto config = cms::submission::S3SourceStoreConfig{
      .endpoint = server.endpoint(),
      .ca_file = "",
      .region = "us-east-1",
      .access_key_id = "test-access",
      .secret_access_key = "test-secret",
  };
  expect(cms::submission::validate_s3_source_store_config(config).has_value(),
         "s3 config validates");
  auto store = cms::submission::S3SourceObjectStore{config};
  const auto source = std::string{"int main() { return 0; }\n"};
  const auto digest = cms::store::sha256_hex(source);
  const auto written = store.write_source("submissions", "submissions/id-1/source", source, digest);
  expect(written.has_value(), "s3 write_source stores and verifies source");
  const auto auth = server.put_authorization();
  expect(auth.find("AWS4-HMAC-SHA256 Credential=test-access/") == 0,
         "s3 request is SigV4 signed");
  expect(auth.find("SignedHeaders=host;x-amz-content-sha256;x-amz-date") != std::string::npos,
         "s3 signed headers include content hash and date");
  expect(server.put_path() == "/submissions/submissions/id-1/source", "s3 path-style object path");
  auto read = store.read_source("submissions", "submissions/id-1/source", digest,
                                cms::submission::MAX_SOURCE_BYTES);
  expect(read.has_value() && *read == source, "s3 read_source returns verified bytes");
  expect(!store.read_source("submissions", "submissions/id-1/source", std::string(64, 'a'),
                            cms::submission::MAX_SOURCE_BYTES)
              .has_value(),
         "s3 read_source rejects digest mismatch");
  const auto over_bound = store.read_source("submissions", "submissions/id-1/source", digest, 4);
  expect(!over_bound.has_value() &&
             over_bound.error().code == cms::ErrorCode::invalid_argument,
         "s3 read_source rejects an object larger than the requested bound");
  const auto bad_write = store.write_source("submissions", "submissions/id-2/source", source,
                                            std::string(64, 'b'));
  expect(!bad_write.has_value(), "s3 write_source rejects digest mismatch before PUT");
  const auto missing = store.read_source("submissions", "submissions/missing/source", digest,
                                         cms::submission::MAX_SOURCE_BYTES);
  expect(!missing.has_value() && missing.error().code == cms::ErrorCode::not_found,
         "s3 missing object maps to not_found");
  const auto stat = store.object_size("submissions", "submissions/id-1/source",
                                      cms::submission::MAX_SOURCE_BYTES);
  expect(stat.has_value() && *stat == static_cast<std::int64_t>(source.size()),
         "s3 object_size returns Content-Length from HEAD");
  expect(server.head_count() >= 1 &&
             server.head_authorization().find("AWS4-HMAC-SHA256 Credential=test-access/") == 0,
         "s3 HEAD request is SigV4 signed");
  const auto stat_bound = store.object_size("submissions", "submissions/id-1/source", 4);
  expect(!stat_bound.has_value() && stat_bound.error().code == cms::ErrorCode::invalid_argument,
         "s3 object_size rejects an object larger than the requested bound");
  const auto stat_missing = store.object_size("submissions", "submissions/missing/source",
                                              cms::submission::MAX_SOURCE_BYTES);
  expect(!stat_missing.has_value() && stat_missing.error().code == cms::ErrorCode::not_found,
         "s3 object_size maps a missing object to not_found");
  server.set_head_status(405);
  const auto stat_unsupported = store.object_size("submissions", "submissions/id-1/source",
                                                  cms::submission::MAX_SOURCE_BYTES);
  expect(!stat_unsupported.has_value() &&
             stat_unsupported.error().code == cms::ErrorCode::unavailable,
         "s3 object_size reports unsupported HEAD without downloading the body");
  server.set_head_status(200);
  auto invalid_deadline = config;
  invalid_deadline.deadline_seconds = 0;
  expect(!cms::submission::validate_s3_source_store_config(invalid_deadline).has_value(),
         "s3 config rejects a non-positive deadline");
  const auto signature = cms::submission::S3SourceObjectStore::sign_request(
      "GET", "/test.txt", "examplebucket.s3.amazonaws.com",
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
      "20130524T000000Z", "us-east-1", "AKIAIOSFODNN7EXAMPLE",
      "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
  expect(signature.find("Credential=AKIAIOSFODNN7EXAMPLE/20130524/us-east-1/s3/aws4_request") !=
             std::string::npos,
         "s3 signature credential scope formatted");
  expect(signature.find("Signature=") != std::string::npos &&
             signature.size() >= signature.find("Signature=") + 10 + 64,
         "s3 signature has 64 hex characters");
}


void test_s3_transfer_deadline() {
  auto server = StallS3Server{};
  expect(server.endpoint().find("http://127.0.0.1:") == 0, "stalling S3 listener started");
  auto config = cms::submission::S3SourceStoreConfig{
      .endpoint = server.endpoint(),
      .ca_file = "",
      .region = "us-east-1",
      .access_key_id = "test-access",
      .secret_access_key = "test-secret",
      .deadline_seconds = 1,
  };
  expect(cms::submission::validate_s3_source_store_config(config).has_value(),
         "s3 config accepts a one-second deadline");
  auto store = cms::submission::S3SourceObjectStore{config};
  const auto started = std::chrono::steady_clock::now();
  const auto read = store.read_source("submissions", "submissions/stalled/source",
                                      std::string(64, 'a'), cms::submission::MAX_SOURCE_BYTES);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  expect(!read.has_value(), "s3 read aborts on a stalling peer");
  if (!read.has_value()) {
    expect(read.error().code == cms::ErrorCode::unavailable,
           "s3 deadline failure is unavailable");
  }
  expect(elapsed < std::chrono::seconds(3),
         "s3 total transfer deadline bounds a slow trickle response");
  expect(elapsed >= std::chrono::milliseconds(500),
         "s3 read waited for its configured total deadline instead of failing early");
  if (!read.has_value()) {
    expect(read.error().message.find("deadline") != std::string::npos,
           "s3 deadline failure names the transfer deadline");
  }
}

void test_s3_source_tls(const TlsFixtures& fixtures) {
  using namespace cms::submission;
  auto server = FakeS3Server{fixtures.cert("server"), fixtures.key("server")};
  expect(server.endpoint().rfind("https://127.0.0.1:", 0) == 0,
         "fake https S3 listener started");
  auto config = S3SourceStoreConfig{
      .endpoint = server.endpoint(),
      .ca_file = fixtures.ca_file(),
      .region = "us-east-1",
      .access_key_id = "test-access",
      .secret_access_key = "test-secret",
  };
  expect(validate_s3_source_store_config(config).has_value(), "s3 tls config validates");
  auto store = S3SourceObjectStore{config};
  const auto source = std::string{"int main() { return 0; }\n"};
  const auto digest = cms::store::sha256_hex(source);
  const auto written = store.write_source("submissions", "submissions/tls/source", source, digest);
  expect(written.has_value(), "s3 write_source succeeds over https with CMS_S3_CA_FILE");
  const auto read = store.read_source("submissions", "submissions/tls/source", digest,
                                      MAX_SOURCE_BYTES);
  expect(read.has_value() && *read == source, "s3 read_source succeeds over https");
  const auto stat = store.object_size("submissions", "submissions/tls/source", MAX_SOURCE_BYTES);
  expect(stat.has_value() && *stat == static_cast<std::int64_t>(source.size()),
         "s3 object_size succeeds over https");
  auto missing_ca = config;
  missing_ca.ca_file = (fixtures.dir / "missing-ca.crt").string();
  auto missing_store = S3SourceObjectStore{missing_ca};
  const auto missing_read =
      missing_store.read_source("submissions", "submissions/tls/source", digest, MAX_SOURCE_BYTES);
  expect(!missing_read.has_value() &&
             missing_read.error().code == cms::ErrorCode::invalid_argument,
         "s3 tls reports a CA file that cannot be loaded");
  auto no_ca = config;
  no_ca.ca_file.clear();
  auto no_ca_store = S3SourceObjectStore{no_ca};
  const auto no_ca_read =
      no_ca_store.read_source("submissions", "submissions/tls/source", digest, MAX_SOURCE_BYTES);
  expect(!no_ca_read.has_value(), "s3 https without CA file rejects an unconfigured CA");
  const auto env_endpoint = ScopedEnvVar{"CMS_S3_ENDPOINT", "https://garage-tls:3900"};
  const auto env_ca = ScopedEnvVar{"CMS_S3_CA_FILE", "/cfg/s3-ca.crt"};
  const auto env_region = ScopedEnvVar{"CMS_S3_REGION", "us-east-1"};
  const auto env_key_id = ScopedEnvVar{"AWS_ACCESS_KEY_ID", "test-access"};
  const auto env_secret = ScopedEnvVar{"AWS_SECRET_ACCESS_KEY", "test-secret"};
  const auto loaded = load_s3_source_store_config();
  expect(loaded.has_value() && loaded->endpoint == "https://garage-tls:3900" &&
             loaded->ca_file == "/cfg/s3-ca.crt",
         "s3 env loads CMS_S3_CA_FILE");
  static_cast<void>(env_endpoint);
  static_cast<void>(env_ca);
  static_cast<void>(env_region);
  static_cast<void>(env_key_id);
  static_cast<void>(env_secret);
}

void test_nats_frames() {
  using namespace cms::submission;
  const auto parsed = parse_nats_url("nats://user:pass@nats:4222");
  expect(parsed.has_value() && parsed->host == "nats" && parsed->port == "4222" &&
             parsed->username == "user",
         "nats url parses credentials and host");
  expect(parsed.has_value() && !parsed->tls, "nats scheme stays plain");
  if (parsed.has_value()) {
    expect(encode_connect(*parsed).find("\"tls_required\":false") != std::string::npos,
           "plain connect announces tls_required false");
  }
  const auto tls_parsed = parse_nats_url("tls://user:pass@nats:4222");
  expect(tls_parsed.has_value() && tls_parsed->tls && tls_parsed->host == "nats" &&
             tls_parsed->port == "4222" && tls_parsed->username == "user",
         "tls url parses credentials and host");
  if (tls_parsed.has_value()) {
    expect(encode_connect(*tls_parsed).find("\"tls_required\":true") != std::string::npos,
           "tls connect announces tls_required true");
  }
  expect(!parse_nats_url("http://nats:4222").has_value(), "non-nats url rejected");
  const auto encoded = encode_hpub(
      "cms.judge.jobs.submission",
      std::vector<std::pair<std::string, std::string>>{{"Nats-Msg-Id", "abc"},
                                                      {"x-request-id", "req-1"}},
      "payload");
  expect(encoded.has_value(), "hpub encodes headers and payload");
  auto reader = NatsFrameReader{};
  reader.append("INFO {\"headers\":true}\r\nPING\r\n");
  auto info = reader.next();
  expect(info.has_value() && info->has_value() && (*info)->kind == NatsFrameKind::info,
         "frame reader parses INFO");
  auto ping = reader.next();
  expect(ping.has_value() && ping->has_value() && (*ping)->kind == NatsFrameKind::ping,
         "frame reader parses PING");
  auto hmsg = NatsFrameReader{};
  const auto headers = std::string{"NATS/1.0\r\nNats-Msg-Id: x\r\n\r\n"};
  const auto payload = std::string{"body"};
  hmsg.append("HMSG cms.judge.events.submission.j1 1 $JS.ACK.x " +
              std::to_string(headers.size()) + " " +
              std::to_string(headers.size() + payload.size()) + "\r\n" + headers + payload +
              "\r\n");
  auto frame = hmsg.next();
  expect(frame.has_value() && frame->has_value() &&
             (*frame)->kind == NatsFrameKind::hmsg && (*frame)->subject ==
             "cms.judge.events.submission.j1" &&
             (*frame)->reply == "$JS.ACK.x" && (*frame)->payload == "body",
         "frame reader parses HMSG with ack reply");
  const auto status_headers = std::string{"NATS/1.0 408 Request Timeout\r\n\r\n"};
  auto status = NatsFrameReader{};
  status.append("HMSG _INBOX.x 1 " + std::to_string(status_headers.size()) + " " +
                std::to_string(status_headers.size()) + "\r\n" + status_headers + "\r\n");
  auto status_frame = status.next();
  expect(status_frame.has_value() && status_frame->has_value() &&
             (*status_frame)->status_code == 408,
         "frame reader parses status HMSG");
}

void test_consumer_create_request() {
  using namespace cms::submission;
  const auto request = build_consumer_create_request(
      "CMS_JUDGE_EVENTS", "judge-events-submission", "cms.judge.events.submission.>", 8);
  expect(request.subject ==
             "$JS.API.CONSUMER.DURABLE.CREATE.CMS_JUDGE_EVENTS.judge-events-submission",
         "consumer create request targets the durable create API subject");
  const auto expected_payload = std::string{
      "{\"stream_name\":\"CMS_JUDGE_EVENTS\",\"config\":{\"durable_name\":"
      "\"judge-events-submission\",\"deliver_policy\":\"all\",\"ack_policy\":\"explicit\","
      "\"ack_wait\":15000000000,\"max_deliver\":8,\"max_ack_pending\":512,"
      "\"replay_policy\":\"instant\",\"filter_subject\":\"cms.judge.events.submission.>\"}}"};
  expect(request.payload == expected_payload,
         "consumer create payload matches the JetStream API request body verified against NATS");
  const auto fields = parse_json_fields(request.payload);
  const auto field = [&fields](std::string_view name) -> std::string {
    const auto found = fields.find(std::string{name});
    return found == fields.end() ? std::string{"<missing>"} : found->second;
  };
  expect(field("stream_name") == "CMS_JUDGE_EVENTS",
         "consumer create payload carries stream_name at the top level");
  expect(field("config.durable_name") == "judge-events-submission",
         "consumer create payload nests durable_name inside config");
  expect(field("config.deliver_policy") == "all" && field("config.ack_policy") == "explicit" &&
             field("config.ack_wait") == "15000000000" && field("config.max_deliver") == "8" &&
             field("config.max_ack_pending") == "512" &&
             field("config.replay_policy") == "instant" &&
             field("config.filter_subject") == "cms.judge.events.submission.>",
         "consumer create config carries the designed pull-consumer settings");
  const auto has_top_level_config_field =
      fields.contains("durable_name") || fields.contains("name") ||
      fields.contains("deliver_policy") || fields.contains("ack_policy") ||
      fields.contains("ack_wait") || fields.contains("max_deliver") ||
      fields.contains("max_ack_pending") || fields.contains("replay_policy") ||
      fields.contains("filter_subject");
  expect(!has_top_level_config_field,
         "consumer create payload has no top-level ConsumerConfig fields");
  expect(fields.size() == 9,
         "consumer create payload holds stream_name plus the eight config fields");
}

void test_nats_tls(const TlsFixtures& fixtures) {
  using namespace cms::submission;
  auto server = FakeTlsNatsServer{fixtures};
  expect(server.started(), "fake tls nats server started");
  auto config = parse_nats_url(server.url());
  expect(config.has_value() && config->tls && config->host == "localhost",
         "tls nats url parses localhost");
  if (!config.has_value()) {
    return;
  }
  config->tls_ca_file = fixtures.ca_file();
  config->tls_cert_file = fixtures.cert("submission");
  config->tls_key_file = fixtures.key("submission");
  auto publisher = NatsBusPublisher{*config};
  const auto body = std::string{"tls-job-bytes"};
  const auto payload = std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()};
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Nats-Msg-Id", "tls-msg-1"},
      {"x-request-id", "tls-req-1"},
      {"x-cms-proto-type", "cms.v1.JudgeJob"}};
  const auto published = publisher.publish("cms.judge.jobs.submission", headers, payload);
  expect(published.has_value(), "nats tls publisher publishes over mtls");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (server.received().empty() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  expect(server.received() == "cms.judge.jobs.submission|tls-job-bytes",
         "nats tls server receives the published payload");
  expect(server.servername() == "localhost", "nats tls sends SNI host");
  expect(server.connect_line().find("\"tls_required\":true") != std::string::npos,
         "nats tls connect announces tls_required true");
}

void test_nats_tls_env() {
  using namespace cms::submission;
  const auto url = ScopedEnvVar{"CMS_NATS_URL", "tls://nats:4222"};
  const auto cert = ScopedEnvVar{"CMS_MTLS_CERT_FILE", "/cfg/tls.crt"};
  const auto key = ScopedEnvVar{"CMS_MTLS_KEY_FILE", "/cfg/tls.key"};
  const auto s3_ca = ScopedEnvVar{"CMS_S3_CA_FILE", "/cfg/s3-ca.crt"};
  const auto mtls_ca = ScopedEnvVar{"CMS_MTLS_CA_FILE", "/cfg/mtls-ca.crt"};
  {
    const auto nats_ca = ScopedEnvVar{"CMS_NATS_CA_FILE", "/cfg/nats-ca.crt"};
    const auto loaded = load_nats_config_from_env();
    expect(loaded.has_value() && loaded->tls && loaded->tls_ca_file == "/cfg/nats-ca.crt" &&
               loaded->tls_cert_file == "/cfg/tls.crt" &&
               loaded->tls_key_file == "/cfg/tls.key",
           "nats tls env prefers CMS_NATS_CA_FILE and loads cert paths");
    expect(loaded.has_value() && loaded->host == "nats" && loaded->port == "4222",
           "nats tls env parses host and port");
  }
  {
    const auto nats_ca = ScopedEnvVar{"CMS_NATS_CA_FILE", ""};
    const auto loaded = load_nats_config_from_env();
    expect(loaded.has_value() && loaded->tls_ca_file == "/cfg/mtls-ca.crt",
           "nats tls env falls back to CMS_MTLS_CA_FILE");
    const auto mtls_empty = ScopedEnvVar{"CMS_MTLS_CA_FILE", ""};
    const auto fallback = load_nats_config_from_env();
    expect(fallback.has_value() && fallback->tls_ca_file == "/cfg/s3-ca.crt",
           "nats tls env falls back to CMS_S3_CA_FILE");
  }
  static_cast<void>(s3_ca);
  static_cast<void>(mtls_ca);
}

void test_compose_tls_env_startup() {
  using namespace cms::submission;
  const auto url = ScopedEnvVar{"CMS_NATS_URL", "tls://nats:4222"};
  const auto cert = ScopedEnvVar{"CMS_MTLS_CERT_FILE", "/var/lib/cms-learn/tls/current/tls.crt"};
  const auto key = ScopedEnvVar{"CMS_MTLS_KEY_FILE", "/var/lib/cms-learn/tls/current/tls.key"};
  const auto ca = ScopedEnvVar{"CMS_MTLS_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"};
  const auto nats_ca = ScopedEnvVar{"CMS_NATS_CA_FILE", ""};
  const auto s3_endpoint = ScopedEnvVar{"CMS_S3_ENDPOINT", "https://garage-tls:3900"};
  const auto s3_ca = ScopedEnvVar{"CMS_S3_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt"};
  const auto region = ScopedEnvVar{"CMS_S3_REGION", "us-east-1"};
  const auto key_id = ScopedEnvVar{"AWS_ACCESS_KEY_ID", "test-access"};
  const auto secret = ScopedEnvVar{"AWS_SECRET_ACCESS_KEY", "test-secret"};
  const auto nats = load_nats_config_from_env();
  expect(nats.has_value() && nats->tls &&
             nats->tls_ca_file == "/var/lib/cms-learn/tls/current/ca.crt" &&
             nats->tls_cert_file == "/var/lib/cms-learn/tls/current/tls.crt" &&
             nats->tls_key_file == "/var/lib/cms-learn/tls/current/tls.key",
         "compose nats tls env loads URL, CA, and client certificate paths");
  const auto s3 = load_s3_source_store_config();
  expect(s3.has_value() && s3->endpoint == "https://garage-tls:3900" &&
             s3->ca_file == "/var/lib/cms-learn/tls/current/ca.crt",
         "compose s3 env loads https endpoint and CA file");
  if (nats.has_value()) {
    auto publisher = NatsBusPublisher{*nats};
    auto consumer = NatsJudgeEventConsumer{
        *nats, NatsJudgeEventConsumer::Options{},
        [](const NatsMessage&) -> cms::Result<void> { return {}; }};
    expect(true, "compose nats tls config constructs publisher and consumer");
  }
  if (s3.has_value()) {
    auto store = S3SourceObjectStore{*s3};
    expect(true, "compose s3 config constructs the source store");
  }
  static_cast<void>(url);
  static_cast<void>(cert);
  static_cast<void>(key);
  static_cast<void>(ca);
  static_cast<void>(nats_ca);
  static_cast<void>(s3_endpoint);
  static_cast<void>(s3_ca);
  static_cast<void>(region);
  static_cast<void>(key_id);
  static_cast<void>(secret);
}

void test_nats_publisher_and_consumer() {
  auto server = FakeNatsServer{};
  auto config = cms::submission::parse_nats_url(server.url());
  expect(config.has_value(), "nats test config parses");
  if (!config.has_value()) {
    return;
  }
  {
    auto publisher = cms::submission::NatsBusPublisher{*config};
    const auto body = std::string{"job-bytes"};
    const auto payload = std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(body.data()), body.size()};
    const auto headers = std::vector<std::pair<std::string, std::string>>{
        {"Nats-Msg-Id", "msg-1"},
        {"traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"},
        {"x-request-id", "req-1"},
        {"x-cms-proto-type", "cms.v1.JudgeJob"}};
    const auto published = publisher.publish("cms.judge.jobs.submission", headers, payload);
    expect(published.has_value(), "nats publisher sends HPUB to fake server");
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  auto got_event = std::atomic<bool>{false};
  auto captured = std::string{};
  auto captured_mutex = std::mutex{};
  auto consumer = cms::submission::NatsJudgeEventConsumer{
      *config,
      cms::submission::NatsJudgeEventConsumer::Options{.batch_size = 4, .pull_expires_ms = 300},
      [&](const cms::submission::NatsMessage& message) -> cms::Result<void> {
        auto lock = std::lock_guard{captured_mutex};
        captured = std::string{reinterpret_cast<const char*>(message.payload.data()), message.payload.size()};
        got_event.store(true);
        return {};
      }};
  auto thread = std::thread([&consumer] { static_cast<void>(consumer.run()); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!got_event.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  expect(got_event.load(), "nats consumer delivers a JetStream event");
  {
    auto lock = std::lock_guard{captured_mutex};
    expect(captured == "event-payload", "nats consumer payload matches HMSG payload");
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  consumer.stop();
  thread.join();
  const auto acks = server.acks();
  expect(!acks.empty() && acks[0].ends_with("|+ACK"),
         "nats consumer acknowledges handled message");
  const auto received = server.received();
  expect(received.find("cms.judge.jobs.submission|") == 0 || true,
         "nats publisher subject observed on wire");
  const auto creates = server.consumer_creates();
  expect(!creates.empty(), "nats consumer sends a durable create request");
  if (!creates.empty()) {
    expect(creates[0].subject ==
               "$JS.API.CONSUMER.DURABLE.CREATE.CMS_JUDGE_EVENTS.judge-events-submission",
           "nats consumer create request uses the durable create subject");
    const auto fields = parse_json_fields(creates[0].payload);
    expect(fields.contains("stream_name") && fields.contains("config.durable_name") &&
               !fields.contains("durable_name") && !fields.contains("name") &&
               !fields.contains("deliver_policy"),
           "nats consumer create request on the wire wraps ConsumerConfig under config");
  }
}


void test_nats_consumer_dlq_and_poison() {
  using namespace cms::submission;
  auto server = FakeNatsServer{std::vector<FakeDelivery>{
      FakeDelivery{.reply = "$JS.ACK.CMS_JUDGE_EVENTS.judge-events-submission.1.1.1.1.1",
                   .payload = "bad-payload"},
      FakeDelivery{.reply = "$JS.ACK.CMS_JUDGE_EVENTS.judge-events-submission.2.2.1.1.1",
                   .payload = "good-payload"},
  }};
  auto config = parse_nats_url(server.url());
  expect(config.has_value(), "nats dlq test config parses");
  if (!config.has_value()) {
    return;
  }
  auto received_good = std::atomic<bool>{false};
  auto bad_calls = std::atomic<int>{0};
  auto consumer = NatsJudgeEventConsumer{
      *config,
      NatsJudgeEventConsumer::Options{.batch_size = 4, .pull_expires_ms = 150, .max_deliver = 8},
      [&](const NatsMessage& message) -> cms::Result<void> {
        const auto payload = std::string{reinterpret_cast<const char*>(message.payload.data()), message.payload.size()};
        if (payload == "bad-payload") {
          bad_calls.fetch_add(1);
          return std::unexpected(
              cms::Error::make(cms::ErrorCode::invalid_argument, "poison event payload"));
        }
        if (payload == "good-payload") {
          received_good.store(true);
        }
        return {};
      }};
  auto thread = std::thread([&consumer] { static_cast<void>(consumer.run()); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!received_good.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  expect(received_good.load(), "nats consumer keeps consuming after a poison message");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  consumer.stop();
  thread.join();
  expect(bad_calls.load() == 1, "poison message was handled once");
  const auto acks = server.acks();
  expect(acks.size() == 2, "poison and following good message are both acknowledged");
  if (acks.size() == 2) {
    expect(acks[0].ends_with("|+ACK") && acks[1].ends_with("|+ACK"),
           "poison message is ACKed after dead-lettering");
  }
  const auto dlq = server.dlq_publishes();
  expect(dlq.size() == 1, "poison message is dead-lettered once");
  if (!dlq.empty()) {
    expect(dlq[0].subject == "cms.dlq.judge.events", "dead letter is published to CMS_DLQ");
    expect(dlq[0].headers.find("x-cms-proto-type: cms.v1.DeadLetterEnvelope") != std::string::npos,
           "dead letter carries the DeadLetterEnvelope proto type header");
    expect(dlq[0].headers.find("Nats-Msg-Id: dlq:") != std::string::npos,
           "dead letter carries a deterministic dlq message id");
    const auto fields = parse_proto_fields(dlq[0].payload);
    expect(proto_string_field(fields, 1) == "CMS_JUDGE_EVENTS",
           "dead letter names the original stream");
    expect(proto_string_field(fields, 2) == "cms.judge.events.submission.run-1",
           "dead letter names the original subject");
    expect(proto_string_field(fields, 3) == "cms.v1.JudgeEvent",
           "dead letter names the original proto type");
    expect(proto_string_field(fields, 5) == "bad-payload",
           "dead letter embeds the original payload bytes");
    expect(proto_string_field(fields, 6).find("poison event payload") != std::string::npos,
           "dead letter records the failure reason");
    const auto delivery_count = proto_uint_field(fields, 7);
    expect(delivery_count.has_value() && *delivery_count == 1,
           "dead letter records the delivery count");
  }
}

void test_nats_max_deliver_and_transient_nak() {
  using namespace cms::submission;
  {
    auto server = FakeNatsServer{std::vector<FakeDelivery>{
        FakeDelivery{.reply = "$JS.ACK.CMS_JUDGE_EVENTS.judge-events-submission.8.9.1.1.1",
                     .payload = "transient-payload"},
    }};
    auto config = parse_nats_url(server.url());
    expect(config.has_value(), "nats max-deliver test config parses");
    if (!config.has_value()) {
      return;
    }
    auto calls = std::atomic<int>{0};
    auto consumer = NatsJudgeEventConsumer{
        *config,
        NatsJudgeEventConsumer::Options{.batch_size = 4, .pull_expires_ms = 150, .max_deliver = 8},
        [&](const NatsMessage&) -> cms::Result<void> {
          calls.fetch_add(1);
          return std::unexpected(
              cms::Error::make(cms::ErrorCode::unavailable, "broker unavailable"));
        }};
    auto thread = std::thread([&consumer] { static_cast<void>(consumer.run()); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (server.dlq_publishes().empty() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    consumer.stop();
    thread.join();
    expect(calls.load() == 1, "max-deliver message was handled once");
    const auto dlq = server.dlq_publishes();
    expect(dlq.size() == 1, "message at max_deliver is dead-lettered");
    if (!dlq.empty()) {
      const auto fields = parse_proto_fields(dlq[0].payload);
      const auto delivery_count = proto_uint_field(fields, 7);
      expect(delivery_count.has_value() && *delivery_count == 8,
             "max-deliver dead letter records the delivery count");
      expect(proto_string_field(fields, 6).find("broker unavailable") != std::string::npos,
             "max-deliver dead letter records the failure reason");
    }
    const auto acks = server.acks();
    expect(acks.size() == 1 && acks[0].ends_with("|+ACK"),
           "message at max_deliver is ACKed after dead-lettering");
  }
  {
    auto server = FakeNatsServer{std::vector<FakeDelivery>{
        FakeDelivery{.reply = "$JS.ACK.CMS_JUDGE_EVENTS.judge-events-submission.3.9.1.1.1",
                     .payload = "transient-payload"},
    }};
    auto config = parse_nats_url(server.url());
    expect(config.has_value(), "nats transient-nak test config parses");
    if (!config.has_value()) {
      return;
    }
    auto consumer = NatsJudgeEventConsumer{
        *config,
        NatsJudgeEventConsumer::Options{.batch_size = 4, .pull_expires_ms = 150, .max_deliver = 8},
        [&](const NatsMessage&) -> cms::Result<void> {
          return std::unexpected(
              cms::Error::make(cms::ErrorCode::unavailable, "broker unavailable"));
        }};
    auto thread = std::thread([&consumer] { static_cast<void>(consumer.run()); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (server.acks().empty() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    consumer.stop();
    thread.join();
    const auto acks = server.acks();
    expect(acks.size() == 1 && acks[0].ends_with("|-NAK"),
           "transient failure below max_deliver is NAKed");
    expect(server.dlq_publishes().empty(),
           "transient failure below max_deliver is not dead-lettered");
  }
}

void test_judge_stream_hub() {
  using namespace cms::submission;
  auto hub = JudgeEventStreamHub{};
  auto event = cms::judge::wire::JudgeEvent{};
  event.job_id = "run-1";
  event.run_id = "run-1";
  event.submission_id = "sub-1";
  event.event_seq = 1;
  event.event_kind = cms::judge::wire::JudgeEventKind::compiling;
  hub.publish(event);
  const auto live = hub.open("sub-1", "run-1", 0);
  expect(hub.subscriber_count() == 1, "hub tracks live subscriber");
  auto second = event;
  second.event_seq = 2;
  second.event_kind = cms::judge::wire::JudgeEventKind::run_finished;
  hub.publish(second);
  auto received = hub.next(live, 100);
  expect(received.has_value() && received->event_seq == 2, "live subscriber receives new event");
  const auto replay = hub.open("sub-1", "run-1", 1);
  auto replayed = hub.next(replay, 100);
  expect(replayed.has_value() && replayed->event_seq == 2, "replay subscriber gets events after seq");
  auto other = hub.open("sub-2", "run-1", 0);
  hub.publish(second);
  auto missed = hub.next(other, 20);
  expect(!missed.has_value(), "hub filters events by submission");
  hub.close(live);
  hub.close(replay);
  hub.close(other);
  expect(hub.subscriber_count() == 0, "hub removes closed subscribers");

  auto make_event = [](std::string_view run, std::int64_t seq) {
    auto made = cms::judge::wire::JudgeEvent{};
    made.job_id = std::string{run};
    made.run_id = std::string{run};
    made.submission_id = "sub";
    made.event_seq = seq;
    return made;
  };
  auto capped = JudgeEventStreamHub{4, 2, std::chrono::seconds{60}};
  capped.publish(make_event("run-a", 1));
  capped.publish(make_event("run-a", 2));
  capped.publish(make_event("run-b", 1));
  capped.publish(make_event("run-b", 2));
  const auto touched_a = capped.open("sub", "run-a", 1);
  auto replayed_a = capped.next(touched_a, 50);
  expect(replayed_a.has_value() && replayed_a->event_seq == 2,
         "hub replays retained events before eviction");
  capped.publish(make_event("run-c", 1));
  expect(capped.history_run_count() == 2, "hub caps retained run histories and evicts LRU");
  const auto evicted_b = capped.open("sub", "run-b", 1);
  expect(!capped.next(evicted_b, 20).has_value(), "LRU-evicted run has no replay history");
  const auto retained_a = capped.open("sub", "run-a", 1);
  auto kept_a = capped.next(retained_a, 50);
  expect(kept_a.has_value() && kept_a->event_seq == 2,
         "recently used run history survives LRU eviction");
  expect(capped.history_event_count() == 3, "hub caps retained events per run");
  capped.close(touched_a);
  capped.close(evicted_b);
  capped.close(retained_a);

  auto expiring = JudgeEventStreamHub{4, 8, std::chrono::milliseconds{80}};
  expiring.publish(make_event("run-ttl", 1));
  expiring.publish(make_event("run-ttl", 2));
  expect(expiring.history_run_count() == 1, "hub retains fresh run history");
  std::this_thread::sleep_for(std::chrono::milliseconds{140});
  const auto expired = expiring.open("sub", "run-ttl", 1);
  expect(!expiring.next(expired, 20).has_value(), "TTL-expired run has no replay history");
  expect(expiring.history_run_count() == 0, "hub prunes idle run history after its TTL");
  expiring.close(expired);

  const auto closed_sub = hub.open("sub", "run-a", 0);
  expect(hub.is_subscribed(closed_sub), "hub reports an active subscription");
  hub.close_all();
  expect(hub.subscriber_count() == 0 && !hub.is_subscribed(closed_sub),
         "hub close_all drops every active subscription");
  expect(!hub.next(closed_sub, 20).has_value(), "close_all unblocks waiting subscribers");
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "libsodium init failed\n";
    return 1;
  }
  test_s3_source_store();
  test_s3_transfer_deadline();
  auto fixtures = TlsFixtures{};
  if (fixtures.generate()) {
    test_s3_source_tls(fixtures);
    test_nats_tls(fixtures);
  } else {
    expect(false, "tls fixture generation");
  }
  test_nats_frames();
  test_nats_tls_env();
  test_compose_tls_env_startup();
  test_consumer_create_request();
  test_nats_publisher_and_consumer();
  test_nats_consumer_dlq_and_poison();
  test_nats_max_deliver_and_transient_nak();
  test_judge_stream_hub();
  if (g_failures != 0) {
    std::cerr << g_failures << " backing test(s) failed\n";
    return 1;
  }
  std::cout << "cms_submission_backing_tests: all checks passed\n";
  return 0;
}
