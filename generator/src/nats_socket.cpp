#include "nats_socket.hpp"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <algorithm>
#include <string>

#include <climits>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/ssl.h>
#include <openssl/tls1.h>

namespace cms::generate::detail {
namespace {

constexpr int SEND_TIMEOUT_SECONDS = 5;
constexpr std::size_t READ_CHUNK_BYTES = 8192;
constexpr std::size_t MAX_SSL_WRITE_BYTES = 1U << 20U;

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
  fd_ = fd;
  return {};
}

auto NatsConnection::start_tls(const NatsConfig& config) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  if (config.ca_file.empty() || config.cert_file.empty() || config.key_file.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "NATS TLS needs CMS_MTLS_CERT_FILE, CMS_MTLS_KEY_FILE and CMS_MTLS_CA_FILE"));
  }
  auto* ctx = SSL_CTX_new(TLS_client_method());
  if (ctx == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS context creation failed"));
  }
  auto fail = [ctx](std::string_view message) -> Result<void> {
    SSL_CTX_free(ctx);
    return std::unexpected(Error::make(ErrorCode::unavailable, message));
  };
  if (SSL_CTX_load_verify_locations(ctx, config.ca_file.c_str(), nullptr) != 1) {
    return fail("NATS TLS CA file cannot be loaded");
  }
  if (SSL_CTX_use_certificate_chain_file(ctx, config.cert_file.c_str()) != 1) {
    return fail("NATS TLS client certificate cannot be loaded");
  }
  if (SSL_CTX_use_PrivateKey_file(ctx, config.key_file.c_str(), SSL_FILETYPE_PEM) != 1) {
    return fail("NATS TLS client key cannot be loaded");
  }
  if (SSL_CTX_check_private_key(ctx) != 1) {
    return fail("NATS TLS client key does not match the certificate");
  }
  auto* ssl = SSL_new(ctx);
  if (ssl == nullptr) {
    return fail("NATS TLS session creation failed");
  }
  SSL_set_fd(ssl, fd_);
  static_cast<void>(SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                             const_cast<char*>(config.server_name.c_str())));
  if (SSL_set1_host(ssl, config.server_name.c_str()) != 1) {
    SSL_free(ssl);
    return fail("NATS TLS server name cannot be verified");
  }
  SSL_set_connect_state(ssl);
  if (SSL_connect(ssl) != 1) {
    SSL_free(ssl);
    return fail("NATS TLS handshake failed");
  }
  ctx_ = ctx;
  ssl_ = ssl;
  return {};
}

auto NatsConnection::write_all(std::string_view data) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  if (ssl_ != nullptr) {
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto chunk = static_cast<int>(
          std::min<std::size_t>(MAX_SSL_WRITE_BYTES, data.size() - offset));
      const auto written = SSL_write(ssl_, data.data() + offset, chunk);
      if (written <= 0) {
        const auto error = SSL_get_error(ssl_, written);
        if (error == SSL_ERROR_WANT_WRITE || error == SSL_ERROR_WANT_READ) {
          continue;
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS write failed"));
      }
      offset += static_cast<std::size_t>(written);
    }
    return {};
  }
  std::size_t offset = 0;
  while (offset < data.size()) {
    const auto sent = ::send(fd_, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
    if (sent < 0) {
      if (errno == EINTR) {
        continue;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
    }
    offset += static_cast<std::size_t>(sent);
  }
  return {};
}

auto NatsConnection::read_into(NatsFrameReader& reader, int timeout_ms) -> Result<bool> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  if (ssl_ == nullptr) {
    pollfd descriptor{fd_, POLLIN, 0};
    const auto ready = ::poll(&descriptor, 1, timeout_ms);
    if (ready < 0) {
      if (errno == EINTR) {
        return false;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
    }
    if (ready == 0) {
      return false;
    }
    const auto revents = static_cast<unsigned int>(descriptor.revents);
    if ((revents & static_cast<unsigned int>(POLLIN)) == 0U) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
    }
    char buffer[READ_CHUNK_BYTES];
    const auto received = ::recv(fd_, buffer, sizeof(buffer), 0);
    if (received <= 0) {
      if (received < 0 && errno == EINTR) {
        return false;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
    }
    reader.append(std::string_view{buffer, static_cast<std::size_t>(received)});
    return true;
  }
  if (SSL_pending(ssl_) == 0) {
    pollfd descriptor{fd_, POLLIN, 0};
    const auto ready = ::poll(&descriptor, 1, timeout_ms);
    if (ready < 0) {
      if (errno == EINTR) {
        return false;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
    }
    if (ready == 0) {
      return false;
    }
  }
  char buffer[READ_CHUNK_BYTES];
  const auto received = SSL_read(ssl_, buffer, static_cast<int>(sizeof(buffer)));
  if (received <= 0) {
    const auto error = SSL_get_error(ssl_, received);
    if (error == SSL_ERROR_ZERO_RETURN) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
    }
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
      return false;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS read failed"));
  }
  reader.append(std::string_view{buffer, static_cast<std::size_t>(received)});
  return true;
}

void NatsConnection::close() {
  if (ssl_ != nullptr) {
    static_cast<void>(SSL_shutdown(ssl_));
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

}  // namespace cms::generate::detail
