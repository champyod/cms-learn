#include <cms/ctl/uds_client.hpp>

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace cms::ctl {
namespace {

constexpr std::size_t FRAME_HEADER_BYTES = 4;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

[[nodiscard]] auto apply_timeouts(int fd, std::int32_t timeout_ms) -> Result<void> {
  if (timeout_ms <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "UDS client timeout_ms must be greater than 0"));
  }
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000) * 1000);
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0 ||
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal,
                    "failed to configure UDS timeouts: " + std::string{std::strerror(errno)}));
  }
  return {};
}

[[nodiscard]] auto read_exact(int fd, std::uint8_t* dst, std::size_t count) -> Result<void> {
  std::size_t offset = 0;
  while (offset < count) {
    const ssize_t n = recv(fd, dst + offset, count - offset, 0);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n == 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "admin socket closed early"));
    }
    if (errno == EINTR) {
      continue;
    }
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    "failed reading admin socket: " + std::string{std::strerror(errno)}));
  }
  return {};
}

[[nodiscard]] auto write_exact(int fd, const std::uint8_t* src, std::size_t count) -> Result<void> {
  std::size_t offset = 0;
  while (offset < count) {
    const ssize_t n = send(fd, src + offset, count - offset, MSG_NOSIGNAL);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    "failed writing admin socket: " + std::string{std::strerror(errno)}));
  }
  return {};
}

void skip_ws(std::string_view json, std::size_t& pos) noexcept {
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' ||
                               json[pos] == '\n')) {
    ++pos;
  }
}

[[nodiscard]] auto read_json_string(std::string_view json, std::size_t& pos)
    -> Result<std::string> {
  if (pos >= json.size() || json[pos] != '"') {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON string"));
  }
  ++pos;
  std::string out;
  while (pos < json.size()) {
    const char ch = json[pos++];
    if (ch == '"') {
      return out;
    }
    if (ch != '\\') {
      out.push_back(ch);
      continue;
    }
    if (pos >= json.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated JSON escape"));
    }
    const char esc = json[pos++];
    switch (esc) {
      case '"':
      case '\\':
      case '/':
        out.push_back(esc);
        break;
      case 'b':
        out.push_back('\b');
        break;
      case 'f':
        out.push_back('\f');
        break;
      case 'n':
        out.push_back('\n');
        break;
      case 'r':
        out.push_back('\r');
        break;
      case 't':
        out.push_back('\t');
        break;
      case 'u':
        if (pos + 4 > json.size()) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "truncated unicode escape"));
        }
        out.append("\\u");
        out.append(json.substr(pos, 4));
        pos += 4;
        break;
      default:
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid JSON escape"));
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON string"));
}

auto skip_json_value(std::string_view json, std::size_t& pos) -> bool {
  skip_ws(json, pos);
  if (pos >= json.size()) {
    return false;
  }
  const char ch = json[pos];
  if (ch == '"') {
    return read_json_string(json, pos).has_value();
  }
  if (ch == '{' || ch == '[') {
    const char open = ch;
    const char close = (open == '{') ? '}' : ']';
    std::size_t depth = 1;
    ++pos;
    while (pos < json.size() && depth > 0) {
      if (json[pos] == '"') {
        if (!read_json_string(json, pos).has_value()) {
          return false;
        }
        continue;
      }
      if (json[pos] == open) {
        ++depth;
      } else if (json[pos] == close) {
        --depth;
      }
      ++pos;
    }
    return depth == 0;
  }
  while (pos < json.size() && json[pos] != ',' && json[pos] != '}' && json[pos] != ']' &&
         json[pos] != ' ' && json[pos] != '\t' && json[pos] != '\r' && json[pos] != '\n') {
    ++pos;
  }
  return true;
}

[[nodiscard]] auto find_object_field_pos(std::string_view obj, std::string_view target_key)
    -> std::size_t {
  std::size_t pos = 0;
  skip_ws(obj, pos);
  if (pos >= obj.size() || obj[pos] != '{') {
    return std::string_view::npos;
  }
  ++pos;
  while (pos < obj.size()) {
    skip_ws(obj, pos);
    if (pos >= obj.size() || obj[pos] == '}') {
      return std::string_view::npos;
    }
    if (obj[pos] != '"') {
      return std::string_view::npos;
    }
    auto key = read_json_string(obj, pos);
    if (!key.has_value()) {
      return std::string_view::npos;
    }
    skip_ws(obj, pos);
    if (pos >= obj.size() || obj[pos] != ':') {
      return std::string_view::npos;
    }
    ++pos;
    skip_ws(obj, pos);
    if (*key == target_key) {
      return pos;
    }
    if (!skip_json_value(obj, pos)) {
      return std::string_view::npos;
    }
    skip_ws(obj, pos);
    if (pos >= obj.size() || obj[pos] == '}') {
      return std::string_view::npos;
    }
    if (obj[pos] != ',') {
      return std::string_view::npos;
    }
    ++pos;
  }
  return std::string_view::npos;
}

[[nodiscard]] auto read_optional_string_field(std::string_view obj, std::string_view key)
    -> std::string {
  std::size_t pos = find_object_field_pos(obj, key);
  if (pos == std::string_view::npos || pos >= obj.size() || obj[pos] != '"') {
    return "";
  }
  auto val = read_json_string(obj, pos);
  return val.has_value() ? *val : "";
}

}  // namespace

auto json_quote(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  for (const char ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (byte < 0x20U) {
          const auto ubyte = static_cast<unsigned int>(byte);
          out.append("\\u00");
          out.push_back(HEX_DIGITS[(ubyte >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[ubyte & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

auto encode_frame(std::string_view payload) -> Result<std::string> {
  if (payload.empty() || payload.size() > MAX_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "frame size out of bounds [1, 1048576]: " + std::to_string(payload.size())));
  }
  const auto length = static_cast<std::uint32_t>(payload.size());
  std::string out;
  out.reserve(FRAME_HEADER_BYTES + payload.size());
  out.push_back(static_cast<char>((length >> 24U) & 0xFFU));
  out.push_back(static_cast<char>((length >> 16U) & 0xFFU));
  out.push_back(static_cast<char>((length >> 8U) & 0xFFU));
  out.push_back(static_cast<char>(length & 0xFFU));
  out.append(payload);
  return out;
}

auto read_frame(int fd) -> Result<std::string> {
  std::array<std::uint8_t, FRAME_HEADER_BYTES> hdr{};
  if (auto ok = read_exact(fd, hdr.data(), hdr.size()); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  const std::uint32_t length = (static_cast<std::uint32_t>(hdr[0]) << 24U) |
                               (static_cast<std::uint32_t>(hdr[1]) << 16U) |
                               (static_cast<std::uint32_t>(hdr[2]) << 8U) |
                               static_cast<std::uint32_t>(hdr[3]);
  if (length == 0 || length > MAX_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "response frame size out of bounds [1, 1048576]: " + std::to_string(length)));
  }
  std::string payload(length, '\0');
  if (auto ok = read_exact(fd, reinterpret_cast<std::uint8_t*>(payload.data()), length);
      !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  return payload;
}

auto write_frame(int fd, std::string_view payload) -> Result<void> {
  auto framed = encode_frame(payload);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  return write_exact(fd, reinterpret_cast<const std::uint8_t*>(framed->data()), framed->size());
}

auto build_request_json(std::string_view method, std::string_view params_json,
                        std::string_view request_id, std::string_view traceparent) -> std::string {
  std::string out;
  out.append("{\"method\":");
  out.append(json_quote(method));
  if (!request_id.empty()) {
    out.append(",\"request_id\":");
    out.append(json_quote(request_id));
  }
  if (!traceparent.empty()) {
    out.append(",\"traceparent\":");
    out.append(json_quote(traceparent));
  }
  out.append(",\"params\":");
  out.append(params_json.empty() ? "{}" : params_json);
  out.push_back('}');
  return out;
}

auto parse_response_envelope(std::string_view raw_json) -> Result<UdsResponse> {
  std::size_t pos = 0;
  skip_ws(raw_json, pos);
  if (pos >= raw_json.size() || raw_json[pos] != '{') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "response is not a JSON object"));
  }
  const std::size_t ok_pos = find_object_field_pos(raw_json, "ok");
  if (ok_pos == std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "response envelope missing 'ok' field"));
  }
  UdsResponse resp;
  resp.raw_json = std::string{raw_json};
  if (raw_json.substr(ok_pos, 4) == "true") {
    resp.ok = true;
  } else if (raw_json.substr(ok_pos, 5) == "false") {
    resp.ok = false;
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "response 'ok' field must be boolean"));
  }
  resp.request_id = read_optional_string_field(raw_json, "request_id");
  resp.traceparent = read_optional_string_field(raw_json, "traceparent");
  if (!resp.ok) {
    const std::size_t err_pos = find_object_field_pos(raw_json, "error");
    if (err_pos != std::string_view::npos && err_pos < raw_json.size() && raw_json[err_pos] == '{') {
      const std::string_view err_slice = raw_json.substr(err_pos);
      resp.error_code = read_optional_string_field(err_slice, "code");
      resp.error_message = read_optional_string_field(err_slice, "message");
    }
  }
  return resp;
}

auto send_request(const UdsClientConfig& config, std::string_view method,
                  std::string_view params_json, std::string_view request_id,
                  std::string_view traceparent) -> Result<UdsResponse> {
  if (config.socket_path.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "admin socket path must be non-empty"));
  }
  sockaddr_un addr{};
  if (config.socket_path.size() >= sizeof(addr.sun_path)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "admin socket path exceeds maximum length: " + config.socket_path));
  }
  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    "failed to create AF_UNIX socket: " + std::string{std::strerror(errno)}));
  }
  if (auto timeout_ok = apply_timeouts(fd, config.timeout_ms); !timeout_ok.has_value()) {
    close(fd);
    return std::unexpected(timeout_ok.error());
  }
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, config.socket_path.data(), config.socket_path.size());
  while (connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    if (errno == EINTR) {
      continue;
    }
    const std::string reason = std::strerror(errno);
    close(fd);
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "cannot connect to admin socket '" + config.socket_path + "': " + reason));
  }

  const std::string req_json = build_request_json(method, params_json, request_id, traceparent);
  if (auto wr = write_frame(fd, req_json); !wr.has_value()) {
    close(fd);
    return std::unexpected(wr.error());
  }
  auto reply = read_frame(fd);
  close(fd);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  return parse_response_envelope(*reply);
}

}  // namespace cms::ctl
