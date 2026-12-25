#include "nats_socket.hpp"

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace cms::submission::detail {
namespace {

constexpr int SEND_TIMEOUT_SECONDS = 5;
constexpr std::size_t READ_CHUNK_BYTES = 8192;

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

auto NatsConnection::write_all(std::string_view data) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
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

void NatsConnection::close() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

}  // namespace cms::submission::detail
