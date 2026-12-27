#include "nats_socket.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace cms::submission::detail {
namespace {

constexpr int SEND_TIMEOUT_SECONDS = 5;
constexpr int TLS_HANDSHAKE_TIMEOUT_SECONDS = 5;
constexpr std::size_t READ_CHUNK_BYTES = 8192;

auto is_ip_literal(const std::string& host) -> bool {
  std::array<unsigned char, sizeof(in6_addr)> buffer{};
  return inet_pton(AF_INET, host.c_str(), buffer.data()) == 1 ||
         inet_pton(AF_INET6, host.c_str(), buffer.data()) == 1;
}

auto poll_until(int fd, short events, std::chrono::steady_clock::time_point deadline) -> int {
  while (true) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               deadline - std::chrono::steady_clock::now())
                               .count();
    pollfd descriptor{fd, events, 0};
    const auto ready = ::poll(&descriptor, 1, remaining > 0 ? static_cast<int>(remaining) : 0);
    if (ready < 0) {
      if (errno == EINTR && std::chrono::steady_clock::now() < deadline) {
        continue;
      }
      return ready < 0 && errno != EINTR ? -1 : 0;
    }
    return ready == 0 ? 0 : 1;
  }
}

auto connect_fd(const NatsConfig& config) -> int {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* resolved = nullptr;
  if (getaddrinfo(config.host.c_str(), config.port.c_str(), &hints, &resolved) != 0 ||
      resolved == nullptr) {
    return -1;
  }
  int fd = -1;
  for (auto* candidate = resolved; candidate != nullptr; candidate = candidate->ai_next) {
    fd = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
    if (fd < 0) {
      continue;
    }
    if (::connect(fd, candidate->ai_addr, candidate->ai_addrlen) == 0) {
      break;
    }
    ::close(fd);
    fd = -1;
  }
  freeaddrinfo(resolved);
  return fd;
}

auto build_tls_context(const NatsConfig& config) -> Result<SSL_CTX*> {
  auto* ctx = SSL_CTX_new(TLS_client_method());
  if (ctx == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS context creation failed"));
  }
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
  if (!config.tls_ca_file.empty()) {
    if (SSL_CTX_load_verify_locations(ctx, config.tls_ca_file.c_str(), nullptr) != 1) {
      SSL_CTX_free(ctx);
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS TLS CA file could not be loaded"));
    }
  } else if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
    SSL_CTX_free(ctx);
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "NATS TLS default verify paths could not be loaded"));
  }
  if (config.tls_cert_file.empty() && config.tls_key_file.empty()) {
    return ctx;
  }
  if (config.tls_cert_file.empty() || config.tls_key_file.empty() ||
      SSL_CTX_use_certificate_chain_file(ctx, config.tls_cert_file.c_str()) != 1 ||
      SSL_CTX_use_PrivateKey_file(ctx, config.tls_key_file.c_str(), SSL_FILETYPE_PEM) != 1 ||
      SSL_CTX_check_private_key(ctx) != 1) {
    SSL_CTX_free(ctx);
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "NATS client TLS certificate could not be loaded"));
  }
  return ctx;
}

auto configure_tls_session(SSL* ssl, const std::string& host) -> Result<void> {
  if (SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
               const_cast<char*>(host.c_str())) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS TLS host name setup failed"));
  }
  X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
  const auto verified = is_ip_literal(host)
                            ? X509_VERIFY_PARAM_set1_ip_asc(param, host.c_str())
                            : X509_VERIFY_PARAM_set1_host(param, host.c_str(), host.size());
  if (verified != 1) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS TLS host verification setup failed"));
  }
  return {};
}

auto handshake_tls(SSL* ssl, int fd) -> Result<void> {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(TLS_HANDSHAKE_TIMEOUT_SECONDS);
  while (true) {
    const auto result = SSL_connect(ssl);
    if (result == 1) {
      return {};
    }
    const auto ssl_error = SSL_get_error(ssl, result);
    short events = 0;
    if (ssl_error == SSL_ERROR_WANT_READ) {
      events = POLLIN;
    } else if (ssl_error == SSL_ERROR_WANT_WRITE) {
      events = POLLOUT;
    } else {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS handshake failed"));
    }
    const auto ready = poll_until(fd, events, deadline);
    if (ready < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS handshake failed"));
    }
    if (ready == 0) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "NATS TLS handshake timed out"));
    }
  }
}

auto write_tls_all(SSL* ssl, int fd, std::string_view data,
                   std::chrono::steady_clock::time_point deadline) -> Result<void> {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const auto written =
        SSL_write(ssl, data.data() + offset, static_cast<int>(data.size() - offset));
    if (written > 0) {
      offset += static_cast<std::size_t>(written);
      continue;
    }
    const auto ssl_error = SSL_get_error(ssl, written);
    short events = 0;
    if (ssl_error == SSL_ERROR_WANT_READ) {
      events = POLLIN;
    } else if (ssl_error == SSL_ERROR_WANT_WRITE) {
      events = POLLOUT;
    } else {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
    }
    const auto ready = poll_until(fd, events, deadline);
    if (ready < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
    }
    if (ready == 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write timed out"));
    }
  }
  return {};
}

auto write_plain_all(int fd, std::string_view data,
                     std::chrono::steady_clock::time_point deadline) -> Result<void> {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const auto sent = ::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
    if (sent > 0) {
      offset += static_cast<std::size_t>(sent);
      continue;
    }
    if (sent < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        const auto ready = poll_until(fd, POLLOUT, deadline);
        if (ready < 0) {
          return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
        }
        if (ready == 0) {
          return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write timed out"));
        }
        continue;
      }
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
  }
  return {};
}

auto read_tls_into(SSL* ssl, int fd, NatsFrameReader& reader,
                   std::chrono::steady_clock::time_point deadline) -> Result<bool> {
  char buffer[READ_CHUNK_BYTES];
  while (true) {
    if (SSL_pending(ssl) == 0) {
      const auto ready = poll_until(fd, POLLIN, deadline);
      if (ready < 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
      }
      if (ready == 0) {
        return false;
      }
    }
    const auto received = SSL_read(ssl, buffer, static_cast<int>(sizeof(buffer)));
    if (received > 0) {
      reader.append(std::string_view{buffer, static_cast<std::size_t>(received)});
      return true;
    }
    const auto ssl_error = SSL_get_error(ssl, received);
    if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
      const auto ready =
          poll_until(fd, ssl_error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, deadline);
      if (ready < 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
      }
      if (ready == 0) {
        return false;
      }
      continue;
    }
    if (ssl_error == SSL_ERROR_SYSCALL && errno == EINTR) {
      continue;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
  }
}

auto read_plain_into(int fd, NatsFrameReader& reader,
                     std::chrono::steady_clock::time_point deadline) -> Result<bool> {
  char buffer[READ_CHUNK_BYTES];
  while (true) {
    const auto ready = poll_until(fd, POLLIN, deadline);
    if (ready < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
    }
    if (ready == 0) {
      return false;
    }
    const auto received = ::recv(fd, buffer, sizeof(buffer), 0);
    if (received > 0) {
      reader.append(std::string_view{buffer, static_cast<std::size_t>(received)});
      return true;
    }
    if (received == 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
    }
    if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
    }
  }
}

}  // namespace

NatsConnection::~NatsConnection() { close(); }

auto NatsConnection::connect(const NatsConfig& config) -> Result<void> {
  close();
  auto fd = connect_fd(config);
  if (fd < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "cannot connect to NATS endpoint"));
  }
  timeval send_timeout{SEND_TIMEOUT_SECONDS, 0};
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) != 0) {
    ::close(fd);
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot configure NATS socket send timeout"));
  }
  const auto flags = ::fcntl(fd, F_GETFL, 0);
  const auto nonblocking = static_cast<unsigned int>(O_NONBLOCK);
  if (flags < 0 || ::fcntl(fd, F_SETFL, static_cast<int>(static_cast<unsigned int>(flags) | nonblocking)) != 0) {
    ::close(fd);
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot configure NATS socket nonblocking mode"));
  }
  fd_ = fd;
  return {};
}

auto NatsConnection::upgrade_tls(const NatsConfig& config) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  if (ssl_ != nullptr) {
    return {};
  }
  auto context = build_tls_context(config);
  if (!context.has_value()) {
    return std::unexpected(context.error());
  }
  ctx_ = *context;
  ssl_ = SSL_new(ctx_);
  if (ssl_ == nullptr) {
    close();
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS session creation failed"));
  }
  if (SSL_set_fd(ssl_, fd_) != 1) {
    close();
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS session setup failed"));
  }
  if (auto configured = configure_tls_session(ssl_, config.host); !configured.has_value()) {
    close();
    return std::unexpected(configured.error());
  }
  if (auto handshaked = handshake_tls(ssl_, fd_); !handshaked.has_value()) {
    close();
    return std::unexpected(handshaked.error());
  }
  if (SSL_get_verify_result(ssl_) != X509_V_OK) {
    close();
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "NATS TLS peer certificate verification failed"));
  }
  return {};
}

auto NatsConnection::write_all(std::string_view data) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(SEND_TIMEOUT_SECONDS);
  if (ssl_ != nullptr) {
    return write_tls_all(ssl_, fd_, data, deadline);
  }
  return write_plain_all(fd_, data, deadline);
}

auto NatsConnection::read_into(NatsFrameReader& reader, int timeout_ms) -> Result<bool> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  if (ssl_ != nullptr) {
    return read_tls_into(ssl_, fd_, reader, deadline);
  }
  return read_plain_into(fd_, reader, deadline);
}

void NatsConnection::close() {
  if (ssl_ != nullptr) {
    SSL_shutdown(ssl_);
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

}  // namespace cms::submission::detail
