#include <cms/submission/s3_source_store.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <netdb.h>
#include <openssl/ssl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <sodium.h>

#include <cms/store/garage_keys.hpp>

namespace cms::submission {
namespace {

constexpr std::size_t MAX_CONTROL_RESPONSE_BYTES = 64U * 1024U;
constexpr std::size_t MAX_HEADER_SLACK_BYTES = 16U * 1024U;
constexpr std::int32_t DEFAULT_DEADLINE_SECONDS = 30;
constexpr std::int32_t MAX_DEADLINE_SECONDS = 3600;
constexpr std::size_t HEX_DIGITS_PER_BYTE = 2;
constexpr unsigned NIBBLE_SHIFT = 4U;
constexpr unsigned NIBBLE_MASK = 0x0FU;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

struct HttpResponse {
  int status{0};
  std::string body;
  std::optional<std::size_t> content_length;
};

auto from_environment(std::string_view name) -> std::string {
  const auto* value = std::getenv(std::string{name}.c_str());
  return value == nullptr ? std::string{} : std::string{value};
}

auto hex_of(std::span<const unsigned char> bytes) -> std::string {
  auto out = std::string{};
  out.reserve(bytes.size() * HEX_DIGITS_PER_BYTE);
  for (const unsigned char byte : bytes) {
    out.push_back(HEX_DIGITS[static_cast<std::size_t>(byte >> NIBBLE_SHIFT)]);
    out.push_back(HEX_DIGITS[static_cast<std::size_t>(byte & NIBBLE_MASK)]);
  }
  return out;
}

auto hmac_sha256(std::span<const unsigned char> key, std::string_view data)
    -> Result<std::array<unsigned char, crypto_auth_hmacsha256_BYTES>> {
  crypto_auth_hmacsha256_state state{};
  if (crypto_auth_hmacsha256_init(&state, key.data(), key.size()) != 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "HMAC initialization failed"));
  }
  crypto_auth_hmacsha256_update(
      &state, reinterpret_cast<const unsigned char*>(data.data()), data.size());
  auto digest = std::array<unsigned char, crypto_auth_hmacsha256_BYTES>{};
  crypto_auth_hmacsha256_final(&state, digest.data());
  return digest;
}

auto sha256_hex_of(std::string_view bytes) -> std::string {
  return cms::store::sha256_hex(bytes);
}

auto is_unreserved(unsigned char ch) -> bool {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
         ch == '-' || ch == '.' || ch == '_' || ch == '~';
}

auto encode_segment(std::string_view text, bool keep_slash) -> std::string {
  auto out = std::string{};
  for (const char raw : text) {
    const auto ch = static_cast<unsigned char>(raw);
    if (is_unreserved(ch) || (keep_slash && ch == '/')) {
      out.push_back(raw);
    } else {
      out.push_back('%');
      out.push_back(HEX_DIGITS[static_cast<std::size_t>(ch >> NIBBLE_SHIFT)]);
      out.push_back(HEX_DIGITS[static_cast<std::size_t>(ch & NIBBLE_MASK)]);
    }
  }
  return out;
}

auto utc_stamps() -> std::pair<std::string, std::string> {
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm utc{};
  gmtime_r(&now, &utc);
  auto date = std::array<char, 16>{};
  auto stamp = std::array<char, 32>{};
  strftime(date.data(), date.size(), "%Y%m%d", &utc);
  strftime(stamp.data(), stamp.size(), "%Y%m%dT%H%M%SZ", &utc);
  return {std::string{date.data()}, std::string{stamp.data()}};
}

auto validate_object_path(std::string_view bucket, std::string_view key) -> Result<void> {
  if (bucket.empty() || bucket.size() > 255) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket is empty or too long"));
  }
  for (const char ch : bucket) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_';
    if (!allowed) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket name is invalid"));
    }
  }
  if (bucket == "." || bucket == ".." || bucket.find("..") != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket name is invalid"));
  }
  if (key.empty() || key.size() > 1024 || key.front() == '/') {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
  }
  for (const char raw : key) {
    const auto ch = static_cast<unsigned char>(raw);
    if (ch < 0x21U || ch == '?' || ch == '#' || ch == '\\') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
    }
  }
  auto segment = std::string_view{key};
  while (true) {
    const auto slash = segment.find('/');
    const auto part = slash == std::string_view::npos ? segment : segment.substr(0, slash);
    if (part.empty() || part == "." || part == "..") {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
    }
    if (slash == std::string_view::npos) {
      break;
    }
    segment = segment.substr(slash + 1);
  }
  return {};
}

auto parse_status_line(std::string_view line) -> int {
  const auto space = line.find(' ');
  if (space == std::string_view::npos) {
    return 0;
  }
  auto code = std::string_view{line.substr(space + 1)};
  if (code.size() < 3) {
    return 0;
  }
  code = code.substr(0, 3);
  int value = 0;
  const auto [ptr, ec] = std::from_chars(code.data(), code.data() + code.size(), value);
  return ec == std::errc{} && ptr == code.data() + code.size() ? value : 0;
}

auto decode_chunked(std::string_view raw, std::size_t max_bytes) -> Result<std::string> {
  auto out = std::string{};
  auto rest = raw;
  while (true) {
    const auto line_end = rest.find("\r\n");
    if (line_end == std::string_view::npos) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "malformed chunked S3 response"));
    }
    auto size_text = rest.substr(0, line_end);
    const auto extension = size_text.find(';');
    if (extension != std::string_view::npos) {
      size_text = size_text.substr(0, extension);
    }
    std::size_t chunk_bytes = 0;
    const auto [ptr, ec] =
        std::from_chars(size_text.data(), size_text.data() + size_text.size(), chunk_bytes, 16);
    if (ec != std::errc{} || ptr != size_text.data() + size_text.size()) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "malformed chunk size in S3 response"));
    }
    rest = rest.substr(line_end + 2);
    if (chunk_bytes == 0) {
      return out;
    }
    if (chunk_bytes > rest.size()) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "malformed chunk size in S3 response"));
    }
    if (chunk_bytes > max_bytes - out.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "S3 object exceeds the allowed size bound"));
    }
    out.append(rest.substr(0, chunk_bytes));
    rest = rest.substr(chunk_bytes);
    if (rest.starts_with("\r\n")) {
      rest = rest.substr(2);
    }
  }
}

auto parse_http_response(std::string_view raw, std::size_t max_bytes) -> Result<HttpResponse> {
  const auto header_end = raw.find("\r\n\r\n");
  if (header_end == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "truncated S3 response"));
  }
  const auto head = raw.substr(0, header_end);
  const auto line_end = head.find("\r\n");
  auto response = HttpResponse{};
  response.status = parse_status_line(line_end == std::string_view::npos ? head : head.substr(0, line_end));
  if (response.status == 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "malformed S3 status line"));
  }
  auto rest = raw.substr(header_end + 4);
  auto chunked = false;
  auto has_length = false;
  std::size_t content_length = 0;
  auto lines = std::string_view{head};
  while (true) {
    const auto newline = lines.find("\r\n");
    const auto line = newline == std::string_view::npos ? lines : lines.substr(0, newline);
    const auto lowered = [&] {
      auto text = std::string{line};
      for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
          ch = static_cast<char>(ch - 'A' + 'a');
        }
      }
      return text;
    }();
    if (lowered.starts_with("transfer-encoding:") && lowered.find("chunked") != std::string::npos) {
      chunked = true;
    } else if (lowered.starts_with("content-length:")) {
      const auto value = std::string_view{lowered}.substr(std::string_view{"content-length:"}.size());
      const auto begin = value.find_first_not_of(" \t");
      if (begin != std::string_view::npos) {
        const auto digits = value.substr(begin);
        const auto [ptr, ec] =
            std::from_chars(digits.data(), digits.data() + digits.size(), content_length);
        has_length = ec == std::errc{} && ptr == digits.data() + digits.size();
      }
    }
    if (newline == std::string_view::npos) {
      break;
    }
    lines = lines.substr(newline + 2);
  }
  if (has_length) {
    response.content_length = content_length;
  }
  if (chunked) {
    auto decoded = decode_chunked(rest, max_bytes);
    if (!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    response.body = std::move(*decoded);
    return response;
  }
  if (has_length && content_length <= rest.size()) {
    rest = rest.substr(0, content_length);
  }
  if (rest.size() > max_bytes) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "S3 object exceeds the allowed size bound"));
  }
  response.body = std::string{rest};
  return response;
}

/// @brief One HTTP exchange with a single wall-clock deadline covering connect, TLS, send and receive.
class Transport {
 public:
  Transport(std::chrono::steady_clock::time_point deadline, std::string ca_file)
      : deadline_(deadline), ca_file_(std::move(ca_file)) {}
  Transport(const Transport&) = delete;
  auto operator=(const Transport&) -> Transport& = delete;
  ~Transport() { close(); }

  auto connect_to(const std::string& host, const std::string& port, bool tls) -> Result<void> {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* resolved = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &resolved) != 0 || resolved == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "cannot resolve S3 endpoint host"));
    }
    auto fd = -1;
    const auto nonblocking = static_cast<unsigned int>(O_NONBLOCK);
    for (auto* candidate = resolved; candidate != nullptr; candidate = candidate->ai_next) {
      fd = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
      if (fd < 0) {
        continue;
      }
      const auto flags = fcntl(fd, F_GETFL, 0);
      if (flags < 0 ||
          fcntl(fd, F_SETFL, static_cast<int>(static_cast<unsigned int>(flags) | nonblocking)) !=
              0) {
        ::close(fd);
        fd = -1;
        continue;
      }
      const auto rc = ::connect(fd, candidate->ai_addr, candidate->ai_addrlen);
      if (rc != 0) {
        if (errno != EINPROGRESS) {
          ::close(fd);
          fd = -1;
          continue;
        }
        const auto waited = wait_connected(fd);
        if (waited == 0) {
          ::close(fd);
          freeaddrinfo(resolved);
          return std::unexpected(deadline_error());
        }
        if (waited < 0) {
          ::close(fd);
          fd = -1;
          continue;
        }
      }
      if (fcntl(fd, F_SETFL, flags) != 0) {
        ::close(fd);
        fd = -1;
        continue;
      }
      break;
    }
    freeaddrinfo(resolved);
    if (fd < 0) {
      if (deadline_exceeded()) {
        return std::unexpected(deadline_error());
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "cannot connect to S3 endpoint"));
    }
    fd_ = fd;
    if (!tls) {
      return {};
    }
    return start_tls(host);
  }

  auto write_all(std::string_view data) -> Result<void> {
    std::size_t offset = 0;
    while (offset < data.size()) {
      if (!set_socket_timeout()) {
        return std::unexpected(deadline_error());
      }
      const auto remaining = data.size() - offset;
      auto chunk = 0;
      if (ssl_ != nullptr) {
        chunk = SSL_write(ssl_, data.data() + offset,
                          static_cast<int>(std::min<std::size_t>(remaining, 16384U)));
      } else {
        chunk = static_cast<int>(::send(fd_, data.data() + offset, remaining, MSG_NOSIGNAL));
      }
      if (chunk <= 0) {
        const auto failure = retryable_io_error(chunk);
        if (failure == IoOutcome::retry) {
          continue;
        }
        if (failure == IoOutcome::deadline) {
          return std::unexpected(deadline_error());
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "S3 request write failed"));
      }
      offset += static_cast<std::size_t>(chunk);
    }
    return {};
  }

  auto read_until_eof(std::size_t max_raw_bytes) -> Result<std::string> {
    auto out = std::string{};
    auto buffer = std::array<char, 4096>{};
    while (true) {
      if (!set_socket_timeout()) {
        return std::unexpected(deadline_error());
      }
      auto chunk = 0;
      if (ssl_ != nullptr) {
        chunk = SSL_read(ssl_, buffer.data(), static_cast<int>(buffer.size()));
      } else {
        chunk = static_cast<int>(::recv(fd_, buffer.data(), buffer.size(), 0));
      }
      if (chunk == 0) {
        return out;
      }
      if (chunk < 0) {
        const auto failure = retryable_io_error(chunk);
        if (failure == IoOutcome::retry) {
          continue;
        }
        if (failure == IoOutcome::deadline) {
          return std::unexpected(deadline_error());
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "S3 response read failed"));
      }
      if (out.size() + static_cast<std::size_t>(chunk) > max_raw_bytes) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "S3 response exceeds the allowed size bound"));
      }
      out.append(buffer.data(), static_cast<std::size_t>(chunk));
    }
  }

  void close() {
    if (ssl_ != nullptr) {
      SSL_free(ssl_);
      ssl_ = nullptr;
    }
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

 private:
  enum class IoOutcome : std::uint8_t { ok, retry, deadline, error };

  [[nodiscard]] auto deadline_exceeded() const -> bool {
    return std::chrono::steady_clock::now() >= deadline_;
  }

  [[nodiscard]] auto deadline_error() const -> Error {
    return Error::make(ErrorCode::unavailable, "S3 request exceeded its transfer deadline");
  }

  [[nodiscard]] auto remaining_ms() const -> int {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               deadline_ - std::chrono::steady_clock::now())
                               .count();
    if (remaining <= 0) {
      return 0;
    }
    return static_cast<int>(std::min<long long>(remaining, 24LL * 3600 * 1000));
  }

  auto set_socket_timeout() -> bool {
    const auto ms = remaining_ms();
    if (ms <= 0) {
      return false;
    }
    timeval timeout{ms / 1000, (ms % 1000) * 1000};
    if (timeout.tv_sec == 0 && timeout.tv_usec == 0) {
      timeout.tv_usec = 1000;
    }
    setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return true;
  }

  [[nodiscard]] auto retryable_io_error(int result) const -> IoOutcome {
    if (ssl_ != nullptr) {
      const auto ssl_error = SSL_get_error(ssl_, result);
      if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
        return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::retry;
      }
    }
    if (errno == EINTR) {
      return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::retry;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::retry;
    }
    if (deadline_exceeded()) {
      return IoOutcome::deadline;
    }
    return IoOutcome::error;
  }

  /// @return 1 when connected, 0 at the deadline, -1 on a socket error.
  auto wait_connected(int fd) const -> int {
    while (true) {
      const auto ms = remaining_ms();
      if (ms <= 0) {
        return 0;
      }
      pollfd descriptor{fd, POLLOUT, 0};
      const auto ready = ::poll(&descriptor, 1, ms);
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        return -1;
      }
      if (ready == 0) {
        return 0;
      }
      auto socket_error = 0;
      socklen_t length = sizeof(socket_error);
      if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) != 0) {
        return -1;
      }
      return socket_error == 0 ? 1 : -1;
    }
  }

  auto start_tls(const std::string& host) -> Result<void> {
    ctx_ = SSL_CTX_new(TLS_client_method());
    if (ctx_ == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "TLS context creation failed"));
    }
    if (!ca_file_.empty()) {
      if (SSL_CTX_load_verify_locations(ctx_, ca_file_.c_str(), nullptr) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "S3 TLS CA file could not be loaded"));
      }
    } else {
      SSL_CTX_set_default_verify_paths(ctx_);
    }
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    ssl_ = SSL_new(ctx_);
    if (ssl_ == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "TLS session creation failed"));
    }
    SSL_set_fd(ssl_, fd_);
    SSL_ctrl(ssl_, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
             const_cast<char*>(host.c_str()));
    while (true) {
      if (!set_socket_timeout()) {
        return std::unexpected(deadline_error());
      }
      const auto rc = SSL_connect(ssl_);
      if (rc == 1) {
        return {};
      }
      const auto ssl_error = SSL_get_error(ssl_, rc);
      if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
        continue;
      }
      if (deadline_exceeded()) {
        return std::unexpected(deadline_error());
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "S3 TLS handshake failed"));
    }
  }

  std::chrono::steady_clock::time_point deadline_;
  std::string ca_file_;
  int fd_{-1};
  SSL_CTX* ctx_{nullptr};
  SSL* ssl_{nullptr};
};

auto http_exchange(const S3SourceObjectStore::Target& target, std::string_view method,
                   std::string_view path, std::string_view body,
                   const std::vector<std::pair<std::string, std::string>>& headers,
                   std::size_t max_bytes, std::int32_t deadline_seconds,
                   const std::string& ca_file) -> Result<HttpResponse> {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(deadline_seconds);
  auto transport = Transport{deadline, ca_file};
  if (auto connected = transport.connect_to(target.host, target.port, target.tls); !connected.has_value()) {
    return std::unexpected(connected.error());
  }
  auto request = std::string{};
  request += method;
  request += ' ';
  request += path;
  request += " HTTP/1.1\r\n";
  for (const auto& [name, value] : headers) {
    request += name;
    request += ": ";
    request += value;
    request += "\r\n";
  }
  request += "Connection: close\r\n";
  if (method != "GET" && method != "HEAD") {
    request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  }
  request += "\r\n";
  request.append(body);
  if (auto written = transport.write_all(request); !written.has_value()) {
    return std::unexpected(written.error());
  }
  if (max_bytes > static_cast<std::size_t>(-1) - MAX_HEADER_SLACK_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 read bound is too large"));
  }
  auto raw = transport.read_until_eof(max_bytes + MAX_HEADER_SLACK_BYTES);
  if (!raw.has_value()) {
    return std::unexpected(raw.error());
  }
  return parse_http_response(*raw, max_bytes);
}

}  // namespace

auto validate_s3_source_store_config(const S3SourceStoreConfig& config) -> Result<void> {
  auto errors = std::string{};
  const auto add = [&](std::string_view issue) {
    if (!errors.empty()) {
      errors += "; ";
    }
    errors += issue;
  };
  const auto scheme_end = config.endpoint.find("://");
  const auto scheme = scheme_end == std::string::npos ? std::string{}
                    : config.endpoint.substr(0, scheme_end);
  if (scheme_end == std::string::npos || scheme_end == 0 ||
      (scheme != "http" && scheme != "https")) {
    add("endpoint must be an http:// or https:// URL");
  } else if (config.endpoint.size() == scheme_end + 3 ||
             config.endpoint.find_first_of("?#@", scheme_end + 3) != std::string::npos) {
    add("endpoint host is missing or contains forbidden characters");
  }
  if (config.region.empty()) {
    add("region is missing");
  }
  if (config.access_key_id.empty()) {
    add("access_key_id is missing");
  }
  if (config.secret_access_key.empty()) {
    add("secret_access_key is missing");
  }
  if (config.deadline_seconds <= 0 || config.deadline_seconds > MAX_DEADLINE_SECONDS) {
    add("deadline_seconds must be in [1, 3600]");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid S3 source store config: " + errors));
  }
  return {};
}

auto load_s3_source_store_config() -> Result<S3SourceStoreConfig> {
  auto region = from_environment("CMS_S3_REGION");
  if (region.empty()) {
    region = "us-east-1";
  }
  auto deadline_seconds = DEFAULT_DEADLINE_SECONDS;
  if (auto text = from_environment("CMS_S3_DEADLINE_SECONDS"); !text.empty()) {
    auto parsed = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "CMS_S3_DEADLINE_SECONDS must be an integer"));
    }
    deadline_seconds = parsed;
  }
  auto config = S3SourceStoreConfig{
      .endpoint = from_environment("CMS_S3_ENDPOINT"),
      .ca_file = from_environment("CMS_S3_CA_FILE"),
      .region = std::move(region),
      .access_key_id = from_environment("AWS_ACCESS_KEY_ID"),
      .secret_access_key = from_environment("AWS_SECRET_ACCESS_KEY"),
      .deadline_seconds = deadline_seconds,
  };
  if (auto valid = validate_s3_source_store_config(config); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return config;
}

S3SourceObjectStore::S3SourceObjectStore(S3SourceStoreConfig config) : config_(std::move(config)) {}

auto S3SourceObjectStore::parse_target() const -> Result<Target> {
  const auto scheme_end = config_.endpoint.find("://");
  if (scheme_end == std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint has no scheme"));
  }
  auto target = Target{};
  target.tls = config_.endpoint.substr(0, scheme_end) == "https";
  const auto rest = std::string_view{config_.endpoint}.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  const auto authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
  target.base_path = slash == std::string_view::npos ? std::string{}
                                                     : std::string{rest.substr(slash)};
  while (!target.base_path.empty() && target.base_path.back() == '/') {
    target.base_path.pop_back();
  }
  const auto colon = authority.rfind(':');
  if (authority.starts_with('[')) {
    const auto close = authority.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint IPv6 host is malformed"));
    }
    target.host = std::string{authority.substr(1, close - 1)};
    if (close + 1 < authority.size() && authority[close + 1] == ':') {
      target.port = std::string{authority.substr(close + 2)};
    }
  } else if (colon != std::string_view::npos) {
    target.host = std::string{authority.substr(0, colon)};
    target.port = std::string{authority.substr(colon + 1)};
  } else {
    target.host = std::string{authority};
  }
  if (target.host.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint host is empty"));
  }
  if (target.port.empty()) {
    target.port = target.tls ? "443" : "80";
  }
  if (target.port.find_first_not_of("0123456789") != std::string::npos || target.port.size() > 5) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint port is invalid"));
  }
  target.host_header = std::string{authority};
  return target;
}

auto S3SourceObjectStore::sign_request(std::string_view method, std::string_view canonical_path,
                                       std::string_view host_header, std::string_view payload_sha256,
                                       std::string_view amz_date, std::string_view region,
                                       std::string_view access_key_id,
                                       std::string_view secret_access_key) -> std::string {
  const auto date = std::string{amz_date.substr(0, 8)};
  const auto scope = date + "/" + std::string{region} + "/s3/aws4_request";
  const auto canonical_headers = "host:" + std::string{host_header} + "\n" +
                                 "x-amz-content-sha256:" + std::string{payload_sha256} + "\n" +
                                 "x-amz-date:" + std::string{amz_date} + "\n";
  constexpr std::string_view SIGNED_HEADERS = "host;x-amz-content-sha256;x-amz-date";
  const auto canonical_request = std::string{method} + "\n" + std::string{canonical_path} + "\n\n" +
                                 canonical_headers + "\n" + std::string{SIGNED_HEADERS} + "\n" +
                                 std::string{payload_sha256};
  const auto string_to_sign = "AWS4-HMAC-SHA256\n" + std::string{amz_date} + "\n" + scope + "\n" +
                              sha256_hex_of(canonical_request);
  const auto initial_key = "AWS4" + std::string{secret_access_key};
  const auto key_bytes = std::span<const unsigned char>{
      reinterpret_cast<const unsigned char*>(initial_key.data()), initial_key.size()};
  auto k_date = hmac_sha256(key_bytes, date);
  if (!k_date.has_value()) {
    return {};
  }
  auto k_region = hmac_sha256(*k_date, region);
  if (!k_region.has_value()) {
    return {};
  }
  auto k_service = hmac_sha256(*k_region, "s3");
  if (!k_service.has_value()) {
    return {};
  }
  auto k_signing = hmac_sha256(*k_service, "aws4_request");
  if (!k_signing.has_value()) {
    return {};
  }
  auto signature = hmac_sha256(*k_signing, string_to_sign);
  if (!signature.has_value()) {
    return {};
  }
  return "AWS4-HMAC-SHA256 Credential=" + std::string{access_key_id} + "/" + scope +
         ", SignedHeaders=" + std::string{SIGNED_HEADERS} + ", Signature=" + hex_of(*signature);
}

auto S3SourceObjectStore::write_source(std::string_view bucket, std::string_view key,
                                       std::string_view bytes, std::string_view sha256_hex)
    -> Result<void> {
  if (auto valid = validate_s3_source_store_config(config_); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_object_path(bucket, key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (!cms::store::is_valid_sha256_hex(sha256_hex)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "source sha256 is malformed"));
  }
  const auto digest = sha256_hex_of(bytes);
  if (digest != sha256_hex) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "source bytes do not match the recorded sha256"));
  }
  auto target = parse_target();
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }
  const auto path = target->base_path + "/" + encode_segment(bucket, false) + "/" +
                    encode_segment(key, true);
  const auto amz_date = utc_stamps().second;
  const auto authorization =
      sign_request("PUT", path, target->host_header, digest, amz_date, config_.region,
                   config_.access_key_id, config_.secret_access_key);
  if (authorization.empty()) {
    return std::unexpected(Error::make(ErrorCode::internal, "S3 request signing failed"));
  }
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Host", target->host_header},
      {"x-amz-content-sha256", digest},
      {"x-amz-date", amz_date},
      {"Authorization", authorization},
  };
  auto put = http_exchange(*target, "PUT", path, bytes, headers, MAX_CONTROL_RESPONSE_BYTES,
                           config_.deadline_seconds, config_.ca_file);
  if (!put.has_value()) {
    return std::unexpected(put.error());
  }
  if (put->status != 200 && put->status != 201 && put->status != 204) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "S3 PutObject refused with status " +
                                           std::to_string(put->status)));
  }
  auto stored = read_source(bucket, key, sha256_hex, MAX_SOURCE_BYTES);
  if (!stored.has_value()) {
    return std::unexpected(Error::make(stored.error().code == ErrorCode::conflict
                                           ? ErrorCode::conflict
                                           : ErrorCode::unavailable,
                                       "S3 PutObject verification failed: " + stored.error().message));
  }
  return {};
}

auto S3SourceObjectStore::read_source(std::string_view bucket, std::string_view key,
                                      std::string_view sha256_hex, std::size_t max_bytes)
    -> Result<std::string> {
  if (auto valid = validate_s3_source_store_config(config_); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (max_bytes == 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 read bound is zero"));
  }
  if (auto valid = validate_object_path(bucket, key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (!cms::store::is_valid_sha256_hex(sha256_hex)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "source sha256 is malformed"));
  }
  auto target = parse_target();
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }
  const auto path = target->base_path + "/" + encode_segment(bucket, false) + "/" +
                    encode_segment(key, true);
  const auto amz_date = utc_stamps().second;
  const auto empty_digest = sha256_hex_of({});
  const auto authorization =
      sign_request("GET", path, target->host_header, empty_digest, amz_date, config_.region,
                   config_.access_key_id, config_.secret_access_key);
  if (authorization.empty()) {
    return std::unexpected(Error::make(ErrorCode::internal, "S3 request signing failed"));
  }
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Host", target->host_header},
      {"x-amz-content-sha256", empty_digest},
      {"x-amz-date", amz_date},
      {"Authorization", authorization},
  };
  auto response = http_exchange(*target, "GET", path, {}, headers, max_bytes,
                                config_.deadline_seconds, config_.ca_file);
  if (!response.has_value()) {
    return std::unexpected(response.error());
  }
  if (response->status == 404) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "no source object at " + std::string{bucket} + "/" +
                                           std::string{key}));
  }
  if (response->status != 200) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "S3 GetObject refused with status " +
                                           std::to_string(response->status)));
  }
  if (response->body.size() > max_bytes) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "S3 object exceeds the allowed size bound"));
  }
  const auto digest = sha256_hex_of(response->body);
  if (digest != sha256_hex) {
    return std::unexpected(Error::make(ErrorCode::conflict,
                                       "stored source object hash does not match its recorded sha256"));
  }
  return response->body;
}

auto S3SourceObjectStore::object_size(std::string_view bucket, std::string_view key,
                                      std::size_t max_bytes) -> Result<std::int64_t> {
  if (auto valid = validate_s3_source_store_config(config_); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (max_bytes == 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 size bound is zero"));
  }
  if (auto valid = validate_object_path(bucket, key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto target = parse_target();
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }
  const auto path = target->base_path + "/" + encode_segment(bucket, false) + "/" +
                    encode_segment(key, true);
  const auto amz_date = utc_stamps().second;
  const auto empty_digest = sha256_hex_of({});
  const auto authorization =
      sign_request("HEAD", path, target->host_header, empty_digest, amz_date, config_.region,
                   config_.access_key_id, config_.secret_access_key);
  if (authorization.empty()) {
    return std::unexpected(Error::make(ErrorCode::internal, "S3 request signing failed"));
  }
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Host", target->host_header},
      {"x-amz-content-sha256", empty_digest},
      {"x-amz-date", amz_date},
      {"Authorization", authorization},
  };
  auto response = http_exchange(*target, "HEAD", path, {}, headers,
                                MAX_CONTROL_RESPONSE_BYTES, config_.deadline_seconds,
                                config_.ca_file);
  if (!response.has_value()) {
    return std::unexpected(response.error());
  }
  if (response->status == 404) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "no source object at " + std::string{bucket} + "/" +
                                           std::string{key}));
  }
  if (response->status == 405 || response->status == 501) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable, "S3 endpoint does not support HEAD object stat"));
  }
  if (response->status != 200) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "S3 HeadObject refused with status " +
                                           std::to_string(response->status)));
  }
  if (!response->content_length.has_value()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "S3 HeadObject returned no Content-Length"));
  }
  const auto size = *response->content_length;
  if (size > max_bytes) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "S3 object exceeds the allowed size bound"));
  }
  if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object size is too large"));
  }
  return static_cast<std::int64_t>(size);
}

auto S3SourceObjectStore::delete_object(std::string_view bucket, std::string_view key)
    -> Result<void> {
  if (auto valid = validate_s3_source_store_config(config_); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_object_path(bucket, key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto target = parse_target();
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }
  const auto path = target->base_path + "/" + encode_segment(bucket, false) + "/" +
                    encode_segment(key, true);
  const auto amz_date = utc_stamps().second;
  const auto empty_digest = sha256_hex_of({});
  const auto authorization =
      sign_request("DELETE", path, target->host_header, empty_digest, amz_date, config_.region,
                   config_.access_key_id, config_.secret_access_key);
  if (authorization.empty()) {
    return std::unexpected(Error::make(ErrorCode::internal, "S3 request signing failed"));
  }
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Host", target->host_header},
      {"x-amz-content-sha256", empty_digest},
      {"x-amz-date", amz_date},
      {"Authorization", authorization},
  };
  auto response = http_exchange(*target, "DELETE", path, {}, headers,
                                MAX_CONTROL_RESPONSE_BYTES, config_.deadline_seconds,
                                config_.ca_file);
  if (!response.has_value()) {
    return std::unexpected(response.error());
  }
  if (response->status == 204 || response->status == 200 || response->status == 404) {
    return {};
  }
  return std::unexpected(Error::make(ErrorCode::unavailable,
                                     "S3 DeleteObject refused with status " +
                                         std::to_string(response->status)));
}

}  // namespace cms::submission
