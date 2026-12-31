#include <cms/generate/nats_wire.hpp>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::generate {
namespace {

constexpr std::size_t MAX_FRAME_BYTES = 32U * 1024U * 1024U;
constexpr std::size_t MAX_CONTROL_LINE_BYTES = 8192;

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

auto parse_headers(std::string_view block, NatsFrame& frame) -> Result<void> {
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

}  // namespace

auto parse_nats_url(std::string_view url, std::string_view client_name) -> Result<NatsConfig> {
  auto rest = std::string_view{};
  auto tls_enabled = false;
  if (url.starts_with("nats://")) {
    rest = url.substr(7);
  } else if (url.starts_with("tls://")) {
    rest = url.substr(6);
    tls_enabled = true;
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS URL must start with nats:// or tls://"));
  }
  if (rest.empty() || rest.find_first_of("?#/ \t\r\n") != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL is malformed"));
  }
  auto config = NatsConfig{};
  config.client_name = std::string{client_name};
  config.tls_enabled = tls_enabled;
  const auto at = rest.find('@');
  if (at != std::string_view::npos) {
    const auto credentials = rest.substr(0, at);
    const auto colon = credentials.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == credentials.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL credentials are malformed"));
    }
    config.username = std::string{credentials.substr(0, colon)};
    config.password = std::string{credentials.substr(colon + 1)};
    rest = rest.substr(at + 1);
  }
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
  } else {
    const auto colon = rest.rfind(':');
    if (colon != std::string_view::npos) {
      config.host = std::string{rest.substr(0, colon)};
      config.port = std::string{rest.substr(colon + 1)};
    } else {
      config.host = std::string{rest};
    }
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
    if (!is_hmsg) {
      auto bytes = parse_size(tokens[size_index]);
      if (!bytes.has_value()) {
        buffer_.clear();
        return Result<NatsFrame>{std::unexpected(bytes.error())};
      }
      const auto total = line_end + 2 + *bytes + 2;
      if (total > MAX_FRAME_BYTES) {
        buffer_.clear();
        return Result<NatsFrame>{std::unexpected(
            Error::make(ErrorCode::invalid_argument, "NATS message exceeds the frame cap"))};
      }
      if (buffer_.size() < total) {
        return std::nullopt;
      }
      frame.payload = buffer_.substr(line_end + 2, *bytes);
      buffer_.erase(0, total);
      return Result<NatsFrame>{std::move(frame)};
    }
    if (tokens.size() < 5) {
      buffer_.clear();
      return Result<NatsFrame>{
          std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed NATS HMSG line"))};
    }
    auto header_bytes = parse_size(tokens[size_index]);
    auto total_bytes = parse_size(tokens[size_index + 1]);
    if (!header_bytes.has_value() || !total_bytes.has_value() || *header_bytes > *total_bytes) {
      buffer_.clear();
      return Result<NatsFrame>{std::unexpected(
          Error::make(ErrorCode::invalid_argument, "malformed NATS HMSG sizes"))};
    }
    const auto frame_total = line_end + 2 + *total_bytes + 2;
    if (frame_total > MAX_FRAME_BYTES) {
      buffer_.clear();
      return Result<NatsFrame>{std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS message exceeds the frame cap"))};
    }
    if (buffer_.size() < frame_total) {
      return std::nullopt;
    }
    const auto header_block = std::string_view{buffer_}.substr(line_end + 2, *header_bytes);
    if (auto valid = parse_headers(header_block, frame); !valid.has_value()) {
      buffer_.erase(0, frame_total);
      return Result<NatsFrame>{std::unexpected(valid.error())};
    }
    frame.payload =
        buffer_.substr(line_end + 2 + *header_bytes, *total_bytes - *header_bytes);
    buffer_.erase(0, frame_total);
    return Result<NatsFrame>{std::move(frame)};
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

auto encode_connect(const NatsConfig& config) -> std::string {
  auto out = std::string{"CONNECT {\"verbose\":false,\"pedantic\":false,\"tls_required\":"};
  out += config.tls_enabled ? "true" : "false";
  out += ",\"name\":";
  append_json_string(out, config.client_name);
  out += ",\"lang\":\"cpp\",\"version\":\"1\",\"protocol\":1,\"headers\":true,\"no_responders\":true";
  if (!config.username.empty()) {
    out += ",\"user\":";
    append_json_string(out, config.username);
    out += ",\"pass\":";
    append_json_string(out, config.password);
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

void append_json_string(std::string& out, std::string_view text) {
  out.push_back('"');
  for (const char ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (byte < 0x20U) {
          constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
          const auto value = static_cast<unsigned int>(byte);
          out += "\\u00";
          out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[value & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

auto build_consumer_create_request(const JetStreamConsumerSpec& spec)
    -> JetStreamConsumerCreateRequest {
  auto payload = std::string{"{\"stream_name\":"};
  append_json_string(payload, spec.stream);
  payload += ",\"config\":{\"durable_name\":";
  append_json_string(payload, spec.durable);
  payload += ",\"deliver_policy\":";
  append_json_string(payload, spec.deliver_policy);
  payload += ",\"ack_policy\":\"explicit\",\"ack_wait\":";
  payload += std::to_string(spec.ack_wait_ns);
  payload += ",\"max_deliver\":";
  payload += std::to_string(spec.max_deliver);
  payload += ",\"max_ack_pending\":";
  payload += std::to_string(spec.max_ack_pending);
  payload += ",\"replay_policy\":\"instant\",\"filter_subject\":";
  append_json_string(payload, spec.filter_subject);
  payload += "}}";
  auto subject = std::string{"$JS.API.CONSUMER.DURABLE.CREATE."};
  subject += spec.stream;
  subject += '.';
  subject += spec.durable;
  return JetStreamConsumerCreateRequest{.subject = std::move(subject), .payload = std::move(payload)};
}

}  // namespace cms::generate
