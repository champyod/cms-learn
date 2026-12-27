#include "nats_protocol.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace cms::judge::runtime {
namespace {

constexpr std::size_t MAX_FRAME_BYTES = 32U * 1024U * 1024U;
constexpr std::size_t MAX_CONTROL_LINE_BYTES = 8192;
constexpr int HANDSHAKE_TIMEOUT_MS = 5000;
constexpr int SEND_TIMEOUT_SECONDS = 5;
constexpr std::size_t READ_CHUNK_BYTES = 8192;
constexpr std::size_t RANDOM_HEX_BYTES = 12;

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

auto parse_size(std::string_view text) -> Result<std::size_t> {
  std::size_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS size field"));
  }
  return value;
}

auto parse_headers(std::string_view block, detail::NatsFrame& frame) -> Result<void> {
  const auto first_end = block.find("\r\n");
  const auto status_line = first_end == std::string_view::npos ? block : block.substr(0, first_end);
  if (!status_line.starts_with("NATS/1.0")) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS header block"));
  }
  if (status_line.size() > 8) {
    auto rest = status_line.substr(9);
    while (!rest.empty() && rest.front() == ' ') {
      rest = rest.substr(1);
    }
    if (rest.size() >= 3) {
      const auto code_text = rest.substr(0, 3);
      int code = 0;
      const auto [ptr, ec] =
          std::from_chars(code_text.data(), code_text.data() + code_text.size(), code);
      if (ec == std::errc{} && ptr == code_text.data() + code_text.size()) {
        frame.status_code = code;
      }
    }
  }
  auto lines = std::string_view{};
  if (first_end != std::string_view::npos) {
    lines = block.substr(first_end + 2);
  }
  while (!lines.empty()) {
    const auto newline = lines.find("\r\n");
    const auto line = newline == std::string_view::npos ? lines : lines.substr(0, newline);
    if (!line.empty()) {
      const auto colon = line.find(':');
      if (colon == std::string_view::npos) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS header line"));
      }
      auto value = line.substr(colon + 1);
      while (!value.empty() && value.front() == ' ') {
        value = value.substr(1);
      }
      frame.headers.emplace_back(std::string{line.substr(0, colon)}, std::string{value});
    }
    if (newline == std::string_view::npos) {
      break;
    }
    lines = lines.substr(newline + 2);
  }
  return {};
}

auto validate_token(std::string_view token, std::string_view field) -> Result<void> {
  if (token.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS " + std::string{field} + " is empty"));
  }
  for (const char ch : token) {
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "NATS " + std::string{field} + " contains whitespace"));
    }
  }
  return {};
}

auto encode_header_block(std::span<const std::pair<std::string, std::string>> headers,
                         std::string& out) -> Result<void> {
  out = "NATS/1.0\r\n";
  for (const auto& [name, value] : headers) {
    if (name.empty() || name.find_first_of(": \r\n") != std::string::npos ||
        value.find_first_of("\r\n") != std::string::npos) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS header"));
    }
    out += name;
    out += ": ";
    out += value;
    out += "\r\n";
  }
  out += "\r\n";
  return {};
}

auto parse_host_port(std::string_view rest, NatsConfig& config) -> Result<void> {
  if (rest.starts_with('[')) {
    const auto close = rest.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL IPv6 host is malformed"));
    }
    config.host = std::string{rest.substr(1, close - 1)};
    if (close + 1 < rest.size()) {
      if (rest[close + 1] != ':') {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL port is malformed"));
      }
      config.port = std::string{rest.substr(close + 2)};
    }
    return {};
  }
  const auto colon = rest.rfind(':');
  if (colon != std::string_view::npos) {
    config.host = std::string{rest.substr(0, colon)};
    config.port = std::string{rest.substr(colon + 1)};
  } else {
    config.host = std::string{rest};
  }
  return {};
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

}  // namespace

auto parse_nats_url(std::string_view url, std::string_view client_name) -> Result<NatsConfig> {
  const auto scheme_end = url.find("://");
  const auto scheme = scheme_end == std::string_view::npos ? std::string_view{} : url.substr(0, scheme_end);
  if (scheme_end == std::string_view::npos || (scheme != "nats" && scheme != "tls")) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS URL must start with nats:// or tls://"));
  }
  auto rest = url.substr(scheme_end + 3);
  if (rest.empty() || rest.find_first_of("?#/ \t\r\n") != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL is malformed"));
  }
  auto config = NatsConfig{};
  config.client_name = std::string{client_name};
  config.tls = scheme == "tls";
  const auto at = rest.find('@');
  if (at != std::string_view::npos) {
    const auto credentials = rest.substr(0, at);
    const auto colon = credentials.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == credentials.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS URL credentials are malformed"));
    }
    config.username = std::string{credentials.substr(0, colon)};
    config.password = std::string{credentials.substr(colon + 1)};
    rest = rest.substr(at + 1);
  }
  if (auto parsed = parse_host_port(rest, config); !parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (auto valid = validate_token(config.host, "host"); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_token(config.client_name, "client name"); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (config.port.empty() || config.port.size() > 5 ||
      config.port.find_first_not_of("0123456789") != std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL port is malformed"));
  }
  auto port = 0;
  const auto [ptr, ec] =
      std::from_chars(config.port.data(), config.port.data() + config.port.size(), port);
  if (ec != std::errc{} || ptr != config.port.data() + config.port.size() || port <= 0 ||
      port > 65535) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL port is out of range"));
  }
  return config;
}

namespace detail {

void NatsFrameReader::append(std::string_view data) { buffer_.append(data); }

auto NatsFrameReader::next() -> std::optional<Result<NatsFrame>> {
  const auto line_end = buffer_.find("\r\n");
  if (line_end == std::string::npos) {
    if (buffer_.size() > MAX_CONTROL_LINE_BYTES) {
      buffer_.clear();
      return Result<NatsFrame>{
          std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS control line is too long"))};
    }
    return std::nullopt;
  }
  const auto line = std::string_view{buffer_}.substr(0, line_end);
  const auto tokens = split_tokens(line);
  if (!tokens.empty() && (tokens[0] == "MSG" || tokens[0] == "HMSG")) {
    return parse_message_frame(line_end, tokens);
  }
  auto frame = NatsFrame{};
  if (line == "PING") {
    frame.kind = NatsFrameKind::ping;
  } else if (line == "PONG") {
    frame.kind = NatsFrameKind::pong;
  } else if (line == "+OK") {
    frame.kind = NatsFrameKind::ok;
  } else if (line.starts_with("-ERR")) {
    frame.kind = NatsFrameKind::err;
    frame.text = std::string{line.substr(line.size() > 4 ? 4 : line.size())};
  } else if (line.starts_with("INFO")) {
    frame.kind = NatsFrameKind::info;
    frame.text = std::string{line.substr(line.size() > 4 ? 4 : line.size())};
  } else {
    frame.kind = NatsFrameKind::other;
    frame.text = std::string{line};
  }
  buffer_.erase(0, line_end + 2);
  return Result<NatsFrame>{std::move(frame)};
}

auto NatsFrameReader::parse_message_frame(std::size_t line_end,
                                          const std::vector<std::string_view>& tokens)
    -> std::optional<Result<NatsFrame>> {
  const bool is_hmsg = tokens[0] == "HMSG";
  const std::size_t expected = is_hmsg ? 5 : 4;
  if (tokens.size() != expected && tokens.size() != expected + 1) {
    buffer_.clear();
    return Result<NatsFrame>{
        std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS message line"))};
  }
  const bool has_reply = tokens.size() == expected + 1;
  auto frame = NatsFrame{};
  frame.kind = is_hmsg ? NatsFrameKind::hmsg : NatsFrameKind::msg;
  frame.subject = std::string{tokens[1]};
  frame.sid = std::string{tokens[2]};
  if (has_reply) {
    frame.reply = std::string{tokens[3]};
  }
  const auto size_index = has_reply ? 4U : 3U;
  const auto header_bytes = is_hmsg ? parse_size(tokens[size_index]) : Result<std::size_t>{0};
  const auto total_bytes = parse_size(is_hmsg ? tokens[size_index + 1] : tokens[size_index]);
  if (!header_bytes.has_value() || !total_bytes.has_value() || *header_bytes > *total_bytes) {
    buffer_.clear();
    return Result<NatsFrame>{
        std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS message sizes"))};
  }
  const auto frame_total = line_end + 2 + *total_bytes + 2;
  if (frame_total > MAX_FRAME_BYTES) {
    buffer_.clear();
    return Result<NatsFrame>{
        std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS message exceeds the frame cap"))};
  }
  if (buffer_.size() < frame_total) {
    return std::nullopt;
  }
  if (is_hmsg) {
    const auto header_block = std::string_view{buffer_}.substr(line_end + 2, *header_bytes);
    if (auto valid = parse_headers(header_block, frame); !valid.has_value()) {
      buffer_.erase(0, frame_total);
      return Result<NatsFrame>{std::unexpected(valid.error())};
    }
  }
  frame.payload = buffer_.substr(line_end + 2 + *header_bytes, *total_bytes - *header_bytes);
  buffer_.erase(0, frame_total);
  return Result<NatsFrame>{std::move(frame)};
}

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

auto NatsConnection::upgrade_tls(const NatsConfig& config) -> Result<void> {
  if (config.ca_file.empty() || config.cert_file.empty() || config.key_file.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "NATS TLS requires CA, client certificate and client key files"));
  }
  timeval recv_timeout{SEND_TIMEOUT_SECONDS, 0};
  if (setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout)) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot configure NATS socket receive timeout"));
  }
  ctx_ = SSL_CTX_new(TLS_client_method());
  if (ctx_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS context creation failed"));
  }
  if (SSL_CTX_load_verify_locations(ctx_, config.ca_file.c_str(), nullptr) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS CA file cannot be loaded"));
  }
  if (SSL_CTX_use_certificate_chain_file(ctx_, config.cert_file.c_str()) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS client certificate cannot be loaded"));
  }
  if (SSL_CTX_use_PrivateKey_file(ctx_, config.key_file.c_str(), SSL_FILETYPE_PEM) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS client key cannot be loaded"));
  }
  if (SSL_CTX_check_private_key(ctx_) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS client key does not match certificate"));
  }
  SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
  ssl_ = SSL_new(ctx_);
  if (ssl_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS session creation failed"));
  }
  if (SSL_set_fd(ssl_, fd_) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS socket binding failed"));
  }
  auto* param = SSL_get0_param(ssl_);
  if (param == nullptr || X509_VERIFY_PARAM_set1_host(param, config.host.c_str(), 0) != 1) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "NATS TLS hostname verification setup failed"));
  }
  if (SSL_ctrl(ssl_, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
               const_cast<char*>(config.host.c_str())) != 1) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS SNI setup failed"));
  }
  if (SSL_connect(ssl_) != 1) {
    const auto verify = SSL_get_verify_result(ssl_);
    auto message = std::string{"NATS TLS handshake failed"};
    if (verify != X509_V_OK) {
      message += ": ";
      message += X509_verify_cert_error_string(verify);
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, message));
  }
  return {};
}

auto NatsConnection::write_all(std::string_view data) -> Result<void> {
  if (fd_ < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection is closed"));
  }
  std::size_t offset = 0;
  if (ssl_ != nullptr) {
    while (offset < data.size()) {
      const auto remaining = data.size() - offset;
      const auto chunk =
          SSL_write(ssl_, data.data() + offset, static_cast<int>(remaining));
      if (chunk <= 0) {
        const auto ssl_error = SSL_get_error(ssl_, chunk);
        if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
          continue;
        }
        if (ssl_error == SSL_ERROR_SYSCALL && errno == EINTR) {
          continue;
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write failed"));
      }
      offset += static_cast<std::size_t>(chunk);
    }
    return {};
  }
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
  const auto buffered = ssl_ != nullptr ? SSL_pending(ssl_) > 0 : false;
  if (!buffered) {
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
  }
  auto buffer = std::array<char, READ_CHUNK_BYTES>{};
  if (ssl_ != nullptr) {
    const auto received = SSL_read(ssl_, buffer.data(), static_cast<int>(buffer.size()));
    if (received > 0) {
      reader.append(std::string_view{buffer.data(), static_cast<std::size_t>(received)});
      return true;
    }
    const auto ssl_error = SSL_get_error(ssl_, received);
    if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE ||
        (ssl_error == SSL_ERROR_SYSCALL && errno == EINTR)) {
      return false;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
  }
  const auto received = ::recv(fd_, buffer.data(), buffer.size(), 0);
  if (received <= 0) {
    if (received < 0 && errno == EINTR) {
      return false;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS connection closed"));
  }
  reader.append(std::string_view{buffer.data(), static_cast<std::size_t>(received)});
  return true;
}

void NatsConnection::close() {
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

auto encode_connect(const NatsConfig& config) -> std::string {
  auto out = std::string{"CONNECT {\"verbose\":false,\"pedantic\":false,\"tls_required\":"};
  out += config.tls ? "true" : "false";
  out += ",";
  out += "\"name\":\"" + config.client_name + "\",\"lang\":\"cpp\",\"version\":\"1\",";
  out += "\"protocol\":1,\"headers\":true,\"no_responders\":true";
  if (!config.username.empty()) {
    out += ",\"user\":\"" + config.username + "\",\"pass\":\"" + config.password + "\"";
  }
  out += "}\r\n";
  return out;
}

auto encode_hpub(std::string_view subject,
                 std::span<const std::pair<std::string, std::string>> headers,
                 std::string_view payload) -> Result<std::string> {
  if (auto valid = validate_token(subject, "subject"); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto block = std::string{};
  if (auto valid = encode_header_block(headers, block); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto out = "HPUB " + std::string{subject} + " " + std::to_string(block.size()) + " " +
             std::to_string(block.size() + payload.size()) + "\r\n";
  out += block;
  out.append(payload);
  out += "\r\n";
  return out;
}

auto encode_pub(std::string_view subject, std::string_view reply, std::string_view payload)
    -> std::string {
  auto out = std::string{"PUB "};
  out += subject;
  if (!reply.empty()) {
    out += ' ';
    out += reply;
  }
  out += ' ';
  out += std::to_string(payload.size());
  out += "\r\n";
  out.append(payload);
  out += "\r\n";
  return out;
}

auto encode_sub(std::string_view subject, std::string_view sid) -> std::string {
  return "SUB " + std::string{subject} + " " + std::string{sid} + "\r\n";
}

auto encode_ack(std::string_view reply_subject, std::string_view token) -> std::string {
  return encode_pub(reply_subject, {}, token);
}

auto make_inbox() -> std::string {
  static std::atomic<std::uint64_t> counter{1};
  const auto seed = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto state = seed ^ (counter.fetch_add(1) * 0x9e3779b97f4a7c15ULL);
  constexpr std::string_view HEX = "0123456789abcdef";
  auto out = std::string{"_INBOX.cms-judge."};
  for (std::size_t i = 0; i < RANDOM_HEX_BYTES; ++i) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    out.push_back(HEX[static_cast<std::size_t>((state >> 59U) & 0x0FU)]);
  }
  return out;
}

auto connect_and_handshake(const NatsConfig& config, NatsConnection& connection,
                           NatsFrameReader& reader) -> Result<void> {
  connection.close();
  reader = NatsFrameReader{};
  if (auto connected = connection.connect(config); !connected.has_value()) {
    return std::unexpected(connected.error());
  }
  auto saw_info = false;
  auto sent_connect = false;
  auto saw_pong = false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(HANDSHAKE_TIMEOUT_MS);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto received = connection.read_into(reader, 200);
    if (!received.has_value()) {
      connection.close();
      return std::unexpected(received.error());
    }
    while (auto parsed = reader.next()) {
      if (!parsed->has_value()) {
        connection.close();
        return std::unexpected(parsed->error());
      }
      const auto& frame = **parsed;
      if (frame.kind == NatsFrameKind::info && !sent_connect) {
        saw_info = true;
        if (config.tls && !connection.is_tls()) {
          if (auto upgraded = connection.upgrade_tls(config); !upgraded.has_value()) {
            connection.close();
            return std::unexpected(upgraded.error());
          }
        }
        auto written = connection.write_all(encode_connect(config) + "PING\r\n");
        if (!written.has_value()) {
          connection.close();
          return std::unexpected(written.error());
        }
        sent_connect = true;
      } else if (frame.kind == NatsFrameKind::ping) {
        auto written = connection.write_all("PONG\r\n");
        if (!written.has_value()) {
          connection.close();
          return std::unexpected(written.error());
        }
      } else if (frame.kind == NatsFrameKind::pong) {
        saw_pong = true;
      } else if (frame.kind == NatsFrameKind::err) {
        connection.close();
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "NATS handshake refused: " + frame.text));
      }
      if (saw_info && saw_pong) {
        return {};
      }
    }
  }
  connection.close();
  return std::unexpected(Error::make(ErrorCode::unavailable, "NATS handshake timed out"));
}

}  // namespace detail
}  // namespace cms::judge::runtime
