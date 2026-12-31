#include "s3_http.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <netdb.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace cms::judge::runtime::detail {
namespace {

constexpr std::size_t MAX_HEADER_SLACK_BYTES = 16U * 1024U;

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
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "malformed chunk size in S3 response"));
    }
    rest = rest.substr(line_end + 2);
    if (chunk_bytes == 0) {
      return out;
    }
    if (chunk_bytes > rest.size()) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "malformed chunk size in S3 response"));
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

auto lowered(std::string_view text) -> std::string {
  auto out = std::string{text};
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return out;
}

auto parse_http_response(std::string_view raw, std::size_t max_bytes) -> Result<HttpResponse> {
  const auto header_end = raw.find("\r\n\r\n");
  if (header_end == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "truncated S3 response"));
  }
  const auto head = raw.substr(0, header_end);
  const auto line_end = head.find("\r\n");
  auto response = HttpResponse{};
  response.status = parse_status_line(line_end == std::string_view::npos ? head
                                                                         : head.substr(0, line_end));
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
    const auto text = lowered(line);
    if (text.starts_with("transfer-encoding:") && text.find("chunked") != std::string::npos) {
      chunked = true;
    } else if (text.starts_with("content-length:")) {
      const auto value = std::string_view{text}.substr(std::string_view{"content-length:"}.size());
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
  explicit Transport(std::chrono::steady_clock::time_point deadline) : deadline_(deadline) {}
  Transport(const Transport&) = delete;
  auto operator=(const Transport&) -> Transport& = delete;
  ~Transport() { close(); }

  auto connect_to(const std::string& host, const std::string& port, bool tls,
                  const std::string& ca_file) -> Result<void> {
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
          fcntl(fd, F_SETFL, static_cast<int>(static_cast<unsigned int>(flags) | nonblocking)) != 0) {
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
    return tls ? start_tls(host, ca_file) : Result<void>{};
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
      return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::error;
    }
    if (result < 0) {
      if (errno == EINTR) {
        return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::retry;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return deadline_exceeded() ? IoOutcome::deadline : IoOutcome::retry;
      }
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

  static auto is_ip_literal(const std::string& host) -> bool {
    std::array<unsigned char, 16> address{};
    return ::inet_pton(AF_INET, host.c_str(), address.data()) == 1 ||
           ::inet_pton(AF_INET6, host.c_str(), address.data()) == 1;
  }

  auto start_tls(const std::string& host, const std::string& ca_file) -> Result<void> {
    if (host.empty() || host.find('\0') != std::string::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "S3 TLS hostname is empty or malformed"));
    }
    ctx_ = SSL_CTX_new(TLS_client_method());
    if (ctx_ == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "TLS context creation failed"));
    }
    if (SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION) != 1) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "TLS minimum protocol configuration failed"));
    }
    if (!ca_file.empty()) {
      if (SSL_CTX_load_verify_locations(ctx_, ca_file.c_str(), nullptr) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "S3 TLS CA file cannot be loaded"));
      }
    } else if (SSL_CTX_set_default_verify_paths(ctx_) != 1) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "TLS default CA verify paths failed"));
    }
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    ssl_ = SSL_new(ctx_);
    if (ssl_ == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "TLS session creation failed"));
    }
    SSL_set_fd(ssl_, fd_);
    SSL_set_hostflags(ssl_, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    if (is_ip_literal(host)) {
#if OPENSSL_VERSION_NUMBER >= 0x40000000L
      if (SSL_set1_ipaddr(ssl_, host.c_str()) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "TLS IP SAN verification setup failed"));
      }
#else
      auto* param = SSL_get0_param(ssl_);
      if (param == nullptr || X509_VERIFY_PARAM_set1_ip_asc(param, host.c_str()) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "TLS IP SAN verification setup failed"));
      }
#endif
    } else {
#if OPENSSL_VERSION_NUMBER >= 0x40000000L
      if (SSL_set1_dnsname(ssl_, host.c_str()) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "TLS hostname verification setup failed"));
      }
#else
      if (SSL_set1_host(ssl_, host.c_str()) != 1) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "TLS hostname verification setup failed"));
      }
#endif
      if (SSL_ctrl(ssl_, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                   const_cast<char*>(host.c_str())) != 1) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "TLS SNI setup failed"));
      }
    }
    while (true) {
      if (!set_socket_timeout()) {
        return std::unexpected(deadline_error());
      }
      const auto rc = SSL_connect(ssl_);
      if (rc == 1) {
        if (SSL_get_verify_result(ssl_) != X509_V_OK) {
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "S3 TLS certificate verification failed"));
        }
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
  int fd_{-1};
  SSL_CTX* ctx_{nullptr};
  SSL* ssl_{nullptr};
};

}  // namespace

auto http_request(bool tls, const std::string& host, const std::string& port,
                  std::string_view method, std::string_view path,
                  const std::vector<std::pair<std::string, std::string>>& headers,
                  std::string_view body, std::size_t max_body_bytes,
                  std::int32_t deadline_seconds,
                  const std::string& ca_file) -> Result<HttpResponse> {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(deadline_seconds);
  auto transport = Transport{deadline};
  if (auto connected = transport.connect_to(host, port, tls, ca_file); !connected.has_value()) {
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
  if (max_body_bytes > static_cast<std::size_t>(-1) - MAX_HEADER_SLACK_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 read bound is too large"));
  }
  auto raw = transport.read_until_eof(max_body_bytes + MAX_HEADER_SLACK_BYTES);
  if (!raw.has_value()) {
    return std::unexpected(raw.error());
  }
  return parse_http_response(*raw, max_body_bytes);
}

}  // namespace cms::judge::runtime::detail
