#include <cms/cache/l1_valkey.hpp>

#include <array>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace cms::cache {
namespace {

void append_issue(std::string& errors, std::string_view issue) {
  if (!errors.empty()) {
    errors.append("; ");
  }
  errors.append(issue);
}

auto has_forbidden_segment_char(std::string_view value, bool forbid_colon) noexcept -> bool {
  for (const char ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte <= 0x20U || byte == 0x7FU) {
      return true;
    }
    if (forbid_colon && ch == ':') {
      return true;
    }
  }
  return false;
}

}  // namespace

auto validate_valkey_config(const ValkeyConfig& config) -> Result<void> {
  std::string errors;
  if (config.host.empty()) {
    append_issue(errors, "host is missing");
  }
  if (config.port == 0) {
    append_issue(errors, "port must be in [1, 65535]");
  }
  if (config.password_env_name.empty()) {
    append_issue(errors, "password_env_name is missing");
  }
  if (config.default_ttl_seconds == 0) {
    append_issue(errors, "default_ttl_seconds must be >= 1");
  }
  if (config.max_entries == 0) {
    append_issue(errors, "max_entries must be >= 1");
  }
  if (config.tls_enabled && config.tls_ca_file.empty()) {
    append_issue(errors, "tls_ca_file is required when tls_enabled is true");
  }
  if (config.tls_cert_file.empty() != config.tls_key_file.empty()) {
    append_issue(errors, "tls_cert_file and tls_key_file must both be set or both empty");
  }
  if (config.connect_timeout_ms <= 0) {
    append_issue(errors, "connect_timeout_ms must be >= 1");
  }
  if (config.io_timeout_ms <= 0) {
    append_issue(errors, "io_timeout_ms must be >= 1");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid Valkey config: " + errors));
  }
  return {};
}

auto format_cache_key(std::string_view ns, std::string_view key) -> Result<std::string> {
  if (ns.empty() || has_forbidden_segment_char(ns, true)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "cache namespace must be non-empty without colons, whitespace, or control characters"));
  }
  if (key.empty() || has_forbidden_segment_char(key, false)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "cache key must be non-empty without whitespace or control characters"));
  }
  std::string out;
  out.reserve(4 + ns.size() + 1 + key.size());
  out.append("cms:");
  out.append(ns);
  out.push_back(':');
  out.append(key);
  return out;
}

auto L1Cache::EntryKeyHash::operator()(const EntryKey& value) const noexcept -> std::size_t {
  const auto h1 = std::hash<std::string>{}(value.ns);
  const auto h2 = std::hash<std::string>{}(value.key);
  return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6U) + (h1 >> 2U));
}

L1Cache::L1Cache(std::size_t capacity) : capacity_(capacity) {}

void L1Cache::put(std::string ns, std::string key, std::string value, std::chrono::seconds ttl) {
  std::lock_guard<std::mutex> lock{mutex_};
  EntryKey entry_key{std::move(ns), std::move(key)};
  if (capacity_ == 0 || ttl <= std::chrono::seconds{0}) {
    if (const auto existing = index_.find(entry_key); existing != index_.end()) {
      entries_.erase(existing->second);
      index_.erase(existing);
    }
    return;
  }

  const auto expires_at = std::chrono::steady_clock::now() + ttl;
  if (const auto existing = index_.find(entry_key); existing != index_.end()) {
    existing->second->value = std::move(value);
    existing->second->expires_at = expires_at;
    entries_.splice(entries_.begin(), entries_, existing->second);
    return;
  }

  while (entries_.size() >= capacity_) {
    const auto& victim = entries_.back();
    index_.erase(victim.entry_key);
    entries_.pop_back();
  }

  entries_.push_front(Entry{
      .entry_key = entry_key,
      .value = std::move(value),
      .expires_at = expires_at,
  });
  index_.emplace(std::move(entry_key), entries_.begin());
}

auto L1Cache::get(std::string_view ns, std::string_view key) -> std::optional<std::string> {
  std::lock_guard<std::mutex> lock{mutex_};
  const EntryKey lookup{std::string{ns}, std::string{key}};
  const auto it = index_.find(lookup);
  if (it == index_.end()) {
    return std::nullopt;
  }
  if (std::chrono::steady_clock::now() >= it->second->expires_at) {
    entries_.erase(it->second);
    index_.erase(it);
    return std::nullopt;
  }
  entries_.splice(entries_.begin(), entries_, it->second);
  return it->second->value;
}

auto L1Cache::invalidate(std::string_view ns, std::string_view key) -> bool {
  std::lock_guard<std::mutex> lock{mutex_};
  const EntryKey lookup{std::string{ns}, std::string{key}};
  const auto it = index_.find(lookup);
  if (it == index_.end()) {
    return false;
  }
  entries_.erase(it->second);
  index_.erase(it);
  return true;
}

auto L1Cache::invalidate_namespace(std::string_view ns) -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  std::size_t removed = 0;
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->entry_key.ns == ns) {
      index_.erase(it->entry_key);
      it = entries_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

void L1Cache::flush_all() {
  std::lock_guard<std::mutex> lock{mutex_};
  entries_.clear();
  index_.clear();
}

auto L1Cache::size() const -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  return entries_.size();
}

auto L1Cache::capacity() const noexcept -> std::size_t { return capacity_; }

namespace {

constexpr std::string_view SLIDING_WINDOW_LUA =
    "local key = KEYS[1] "
    "local now = tonumber(ARGV[1]) "
    "local window = tonumber(ARGV[2]) "
    "local limit = tonumber(ARGV[3]) "
    "local member = ARGV[4] "
    "local cutoff = now - window "
    "redis.call('ZREMRANGEBYSCORE', key, '-inf', cutoff) "
    "local count = redis.call('ZCARD', key) "
    "if count < limit then "
    "  redis.call('ZADD', key, now, member) "
    "  redis.call('PEXPIRE', key, window) "
    "  return {1, count + 1, 0} "
    "end "
    "local oldest = redis.call('ZRANGE', key, 0, 0, 'WITHSCORES') "
    "local retry_after = 1 "
    "if oldest[2] then "
    "  retry_after = math.max(1, math.floor(tonumber(oldest[2]) + window - now)) "
    "end "
    "redis.call('PEXPIRE', key, window) "
    "return {0, count, retry_after}";

struct RespValue {
  using Array = std::vector<RespValue>;
  std::variant<std::monostate, std::string, std::int64_t, Array> data;
};

auto encode_resp_command(std::span<const std::string_view> args) -> std::string {
  std::string out;
  out.push_back('*');
  out.append(std::to_string(args.size()));
  out.append("\r\n");
  for (const auto arg : args) {
    out.push_back('$');
    out.append(std::to_string(arg.size()));
    out.append("\r\n");
    out.append(arg);
    out.append("\r\n");
  }
  return out;
}

auto is_ip_literal(const std::string& host) -> bool {
  std::array<unsigned char, sizeof(in6_addr)> buf{};
  return inet_pton(AF_INET, host.c_str(), buf.data()) == 1 ||
         inet_pton(AF_INET6, host.c_str(), buf.data()) == 1;
}

auto poll_fd(int fd, short events, int timeout_ms) -> int {
  pollfd pfd{.fd = fd, .events = events, .revents = 0};
  int rc = 0;
  do {
    rc = ::poll(&pfd, 1, timeout_ms);
  } while (rc < 0 && errno == EINTR);
  return rc;
}

auto read_env_password(const std::string& env_name) -> Result<std::string> {
  if (env_name.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Valkey password_env_name is empty"));
  }
  const char* raw = std::getenv(env_name.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "required Valkey secret env var is unset: " + env_name));
  }
  return std::string{raw};
}

}  // namespace

struct ValkeyClient::Impl {
  explicit Impl(ValkeyConfig cfg) : config(std::move(cfg)) {}
  ~Impl() { close_locked(); }

  void close_locked() noexcept {
    if (ssl != nullptr) {
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ssl = nullptr;
    }
    if (ctx != nullptr) {
      SSL_CTX_free(ctx);
      ctx = nullptr;
    }
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    read_buf.clear();
    authenticated = false;
  }

  auto write_all_locked(std::string_view data, int timeout_ms) -> Result<void> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey write timed out"));
      }
      if (ssl != nullptr) {
        const int n =
            SSL_write(ssl, data.data() + offset, static_cast<int>(data.size() - offset));
        if (n > 0) {
          offset += static_cast<std::size_t>(n);
          continue;
        }
        const int err = SSL_get_error(ssl, n);
        if (err == SSL_ERROR_WANT_READ) {
          static_cast<void>(poll_fd(fd, POLLIN, static_cast<int>(remaining)));
          continue;
        }
        if (err == SSL_ERROR_WANT_WRITE) {
          static_cast<void>(poll_fd(fd, POLLOUT, static_cast<int>(remaining)));
          continue;
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey TLS write failed"));
      }
      const ssize_t n = ::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
      if (n > 0) {
        offset += static_cast<std::size_t>(n);
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        static_cast<void>(poll_fd(fd, POLLOUT, static_cast<int>(remaining)));
        continue;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey TCP write failed"));
    }
    return {};
  }

  auto fill_buffer_locked(std::chrono::steady_clock::time_point deadline) -> Result<void> {
    std::array<char, 4096> chunk{};
    while (true) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey read timed out"));
      }
      if (ssl != nullptr) {
        if (SSL_pending(ssl) == 0) {
          const int pr = poll_fd(fd, POLLIN, static_cast<int>(remaining));
          if (pr <= 0) {
            return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey read timed out"));
          }
        }
        const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
        if (n > 0) {
          read_buf.append(chunk.data(), static_cast<std::size_t>(n));
          return {};
        }
        const int err = SSL_get_error(ssl, n);
        if (err == SSL_ERROR_WANT_READ) {
          static_cast<void>(poll_fd(fd, POLLIN, static_cast<int>(remaining)));
          continue;
        }
        if (err == SSL_ERROR_WANT_WRITE) {
          static_cast<void>(poll_fd(fd, POLLOUT, static_cast<int>(remaining)));
          continue;
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey TLS connection closed"));
      }
      const int pr = poll_fd(fd, POLLIN, static_cast<int>(remaining));
      if (pr <= 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey read timed out"));
      }
      const ssize_t n = ::recv(fd, chunk.data(), chunk.size(), 0);
      if (n > 0) {
        read_buf.append(chunk.data(), static_cast<std::size_t>(n));
        return {};
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        continue;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey TCP connection closed"));
    }
  }

  auto read_line_locked(std::chrono::steady_clock::time_point deadline) -> Result<std::string> {
    while (true) {
      const auto pos = read_buf.find("\r\n");
      if (pos != std::string::npos) {
        std::string line = read_buf.substr(0, pos);
        read_buf.erase(0, pos + 2);
        return line;
      }
      if (auto filled = fill_buffer_locked(deadline); !filled) {
        return std::unexpected(filled.error());
      }
    }
  }

  auto read_exact_locked(std::size_t count, std::chrono::steady_clock::time_point deadline)
      -> Result<std::string> {
    while (read_buf.size() < count) {
      if (auto filled = fill_buffer_locked(deadline); !filled) {
        return std::unexpected(filled.error());
      }
    }
    std::string out = read_buf.substr(0, count);
    read_buf.erase(0, count);
    return out;
  }

  auto read_resp_locked(std::chrono::steady_clock::time_point deadline) -> Result<RespValue> {
    auto line = read_line_locked(deadline);
    if (!line) {
      return std::unexpected(line.error());
    }
    if (line->empty()) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "empty Valkey RESP reply"));
    }
    const char prefix = (*line)[0];
    const std::string_view body{line->data() + 1, line->size() - 1};
    if (prefix == '+') {
      return RespValue{std::string{body}};
    }
    if (prefix == '-') {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "Valkey error: " + std::string{body}));
    }
    if (prefix == ':') {
      std::int64_t val = 0;
      const auto [ptr, ec] = std::from_chars(body.data(), body.data() + body.size(), val);
      if (ec != std::errc{} || ptr != body.data() + body.size()) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "invalid Valkey integer reply"));
      }
      return RespValue{val};
    }
    if (prefix == '$') {
      std::int64_t len = 0;
      const auto [ptr, ec] = std::from_chars(body.data(), body.data() + body.size(), len);
      if (ec != std::errc{} || ptr != body.data() + body.size() || len < -1) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "invalid Valkey bulk length"));
      }
      if (len == -1) {
        return RespValue{std::monostate{}};
      }
      constexpr std::int64_t MAX_BULK_BYTES = 16LL * 1024LL * 1024LL;
      if (len > MAX_BULK_BYTES) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "Valkey bulk reply too large"));
      }
      auto payload = read_exact_locked(static_cast<std::size_t>(len) + 2, deadline);
      if (!payload) {
        return std::unexpected(payload.error());
      }
      payload->resize(static_cast<std::size_t>(len));
      return RespValue{std::move(*payload)};
    }
    if (prefix == '*') {
      std::int64_t count = 0;
      const auto [ptr, ec] = std::from_chars(body.data(), body.data() + body.size(), count);
      if (ec != std::errc{} || ptr != body.data() + body.size() || count < -1) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "invalid Valkey array count"));
      }
      if (count == -1) {
        return RespValue{std::monostate{}};
      }
      RespValue::Array items;
      items.reserve(static_cast<std::size_t>(count));
      for (std::int64_t i = 0; i < count; ++i) {
        auto item = read_resp_locked(deadline);
        if (!item) {
          return std::unexpected(item.error());
        }
        items.push_back(std::move(*item));
      }
      return RespValue{std::move(items)};
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "unsupported Valkey RESP prefix"));
  }

  auto command_locked(std::span<const std::string_view> args) -> Result<RespValue> {
    const auto encoded = encode_resp_command(args);
    if (auto wr = write_all_locked(encoded, config.io_timeout_ms); !wr) {
      close_locked();
      return std::unexpected(wr.error());
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(config.io_timeout_ms);
    auto reply = read_resp_locked(deadline);
    if (!reply) {
      if (reply.error().message.find("Valkey error:") != 0) {
        close_locked();
      }
      return std::unexpected(reply.error());
    }
    return reply;
  }

  auto ensure_connected_locked() -> Result<void> {
    if (fd >= 0 && authenticated) {
      return {};
    }
    close_locked();
    if (auto valid = validate_valkey_config(config); !valid) {
      return std::unexpected(valid.error());
    }
    auto password = read_env_password(config.password_env_name);
    if (!password) {
      return std::unexpected(password.error());
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    const std::string port_str = std::to_string(config.port);
    const int gai = ::getaddrinfo(config.host.c_str(), port_str.c_str(), &hints, &list);
    if (gai != 0 || list == nullptr) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "Valkey DNS resolution failed"));
    }
    int connected_fd = -1;
    for (addrinfo* cur = list; cur != nullptr; cur = cur->ai_next) {
      const int sock_type = static_cast<int>(
          static_cast<unsigned int>(cur->ai_socktype) |
          static_cast<unsigned int>(SOCK_NONBLOCK) |
          static_cast<unsigned int>(SOCK_CLOEXEC));
      const int sock = ::socket(cur->ai_family, sock_type, cur->ai_protocol);
      if (sock < 0) {
        continue;
      }
      const int rc = ::connect(sock, cur->ai_addr, cur->ai_addrlen);
      if (rc == 0) {
        connected_fd = sock;
        break;
      }
      if (errno == EINPROGRESS) {
        const int pr = poll_fd(sock, POLLOUT, config.connect_timeout_ms);
        if (pr > 0) {
          int so_error = 0;
          socklen_t len = sizeof(so_error);
          if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_error, &len) == 0 && so_error == 0) {
            connected_fd = sock;
            break;
          }
        }
      }
      ::close(sock);
    }
    ::freeaddrinfo(list);
    if (connected_fd < 0) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "Valkey TCP connect failed or timed out"));
    }
    fd = connected_fd;
    if (config.tls_enabled) {
      ctx = SSL_CTX_new(TLS_client_method());
      if (ctx == nullptr) {
        close_locked();
        return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_CTX_new failed"));
      }
      SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
      SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
      if (SSL_CTX_load_verify_locations(ctx, config.tls_ca_file.c_str(), nullptr) != 1) {
        close_locked();
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "failed to load Valkey TLS CA bundle"));
      }
      if (!config.tls_cert_file.empty()) {
        if (SSL_CTX_use_certificate_chain_file(ctx, config.tls_cert_file.c_str()) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, config.tls_key_file.c_str(), SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
          close_locked();
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "failed to load Valkey client TLS cert"));
        }
      }
      ssl = SSL_new(ctx);
      if (ssl == nullptr) {
        close_locked();
        return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_new failed"));
      }
      const std::string& server_name =
          config.tls_server_name.empty() ? config.host : config.tls_server_name;
      X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
      if (is_ip_literal(server_name)) {
        if (X509_VERIFY_PARAM_set1_ip_asc(param, server_name.c_str()) != 1) {
          close_locked();
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "invalid Valkey TLS server IP"));
        }
      } else {
        static_cast<void>(SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                                   const_cast<char*>(server_name.c_str())));
        if (X509_VERIFY_PARAM_set1_host(param, server_name.c_str(), server_name.size()) != 1) {
          close_locked();
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "TLS hostname verify setup failed for Valkey"));
        }
      }
      if (SSL_set_fd(ssl, fd) != 1) {
        close_locked();
        return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_set_fd failed"));
      }
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(config.connect_timeout_ms);
      while (true) {
        const int rc = SSL_connect(ssl);
        if (rc == 1) {
          break;
        }
        const int err = SSL_get_error(ssl, rc);
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
        if (remaining <= 0) {
          close_locked();
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "Valkey TLS handshake timed out"));
        }
        if (err == SSL_ERROR_WANT_READ) {
          static_cast<void>(poll_fd(fd, POLLIN, static_cast<int>(remaining)));
        } else if (err == SSL_ERROR_WANT_WRITE) {
          static_cast<void>(poll_fd(fd, POLLOUT, static_cast<int>(remaining)));
        } else {
          close_locked();
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "Valkey TLS handshake failed"));
        }
      }
      if (SSL_get_verify_result(ssl) != X509_V_OK) {
        close_locked();
        return std::unexpected(Error::make(ErrorCode::permission_denied,
                                           "Valkey TLS certificate verification failed"));
      }
    }
    Result<RespValue> auth_reply;
    if (!config.username.empty()) {
      const std::array<std::string_view, 3> args{"AUTH", config.username, *password};
      auth_reply = command_locked(args);
    } else {
      const std::array<std::string_view, 2> args{"AUTH", *password};
      auth_reply = command_locked(args);
    }
    if (!auth_reply) {
      close_locked();
      return std::unexpected(Error::make(ErrorCode::permission_denied, "Valkey ACL AUTH failed"));
    }
    authenticated = true;
    return {};
  }

  ValkeyConfig config;
  std::mutex mutex;
  int fd{-1};
  SSL_CTX* ctx{nullptr};
  SSL* ssl{nullptr};
  std::string read_buf;
  bool authenticated{false};
  std::atomic<std::uint64_t> member_seq{0};
};

ValkeyClient::ValkeyClient(ValkeyConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}

ValkeyClient::~ValkeyClient() { close(); }

void ValkeyClient::close() noexcept {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  impl_->close_locked();
}

auto ValkeyClient::ping() -> Result<void> {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::array<std::string_view, 1> args{"PING"};
  auto reply = impl_->command_locked(args);
  if (!reply) {
    return std::unexpected(reply.error());
  }
  return {};
}

auto ValkeyClient::get(std::string_view key) -> Result<std::optional<std::string>> {
  if (key.empty() || has_forbidden_segment_char(key, false)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid Valkey key"));
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::array<std::string_view, 2> args{"GET", key};
  auto reply = impl_->command_locked(args);
  if (!reply) {
    return std::unexpected(reply.error());
  }
  if (std::holds_alternative<std::monostate>(reply->data)) {
    return std::optional<std::string>{std::nullopt};
  }
  if (const auto* str = std::get_if<std::string>(&reply->data); str != nullptr) {
    return std::optional<std::string>{*str};
  }
  return std::unexpected(Error::make(ErrorCode::unavailable, "unexpected Valkey GET reply type"));
}

auto ValkeyClient::set(std::string_view key, std::string_view value, std::chrono::seconds ttl)
    -> Result<void> {
  if (key.empty() || has_forbidden_segment_char(key, false) || ttl.count() <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid Valkey SET argument"));
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string ttl_str = std::to_string(ttl.count());
  const std::array<std::string_view, 5> args{"SET", key, value, "EX", ttl_str};
  auto reply = impl_->command_locked(args);
  if (!reply) {
    return std::unexpected(reply.error());
  }
  return {};
}

auto ValkeyClient::del(std::string_view key) -> Result<bool> {
  if (key.empty() || has_forbidden_segment_char(key, false)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid Valkey key"));
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::array<std::string_view, 2> args{"DEL", key};
  auto reply = impl_->command_locked(args);
  if (!reply) {
    return std::unexpected(reply.error());
  }
  if (const auto* count = std::get_if<std::int64_t>(&reply->data); count != nullptr) {
    return *count > 0;
  }
  return std::unexpected(Error::make(ErrorCode::unavailable, "unexpected Valkey DEL reply type"));
}

auto ValkeyClient::check_rate_limit(std::string_view bucket_key,
                                    std::int64_t max_requests,
                                    std::chrono::milliseconds window,
                                    std::int64_t now_epoch_ms) -> Result<RateLimitResult> {
  if (bucket_key.empty() || has_forbidden_segment_char(bucket_key, false)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid rate-limit bucket key"));
  }
  if (max_requests <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "rate-limit max_requests must be >= 1"));
  }
  if (window.count() <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "rate-limit window must be >= 1ms"));
  }
  const std::int64_t now_ms =
      now_epoch_ms > 0 ? now_epoch_ms
                       : std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const auto seq = impl_->member_seq.fetch_add(1, std::memory_order_relaxed);
  const std::string now_str = std::to_string(now_ms);
  const std::string win_str = std::to_string(window.count());
  const std::string lim_str = std::to_string(max_requests);
  const std::string member = now_str + ":" + std::to_string(seq);
  const std::array<std::string_view, 8> args{
      "EVAL", SLIDING_WINDOW_LUA, "1", bucket_key, now_str, win_str, lim_str, member};
  auto reply = impl_->command_locked(args);
  if (!reply) {
    return std::unexpected(reply.error());
  }
  const auto* arr = std::get_if<RespValue::Array>(&reply->data);
  if (arr == nullptr || arr->size() != 3) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "malformed Valkey rate-limit EVAL reply"));
  }
  const auto* allowed = std::get_if<std::int64_t>(&(*arr)[0].data);
  const auto* count = std::get_if<std::int64_t>(&(*arr)[1].data);
  const auto* retry_after = std::get_if<std::int64_t>(&(*arr)[2].data);
  if (allowed == nullptr || count == nullptr || retry_after == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "malformed Valkey rate-limit tuple"));
  }
  return RateLimitResult{
      .allowed = (*allowed != 0),
      .current_count = *count,
      .limit = max_requests,
      .retry_after_ms = *retry_after,
  };
}

}  // namespace cms::cache
