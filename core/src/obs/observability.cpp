#include <cms/obs/observability.hpp>

#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <sodium.h>
#include <spdlog/pattern_formatter.h>

namespace cms::obs {
namespace {

constexpr std::size_t TRACEPARENT_LENGTH = 55;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
constexpr std::array<std::string_view, 13> REDACTED_KEY_STEMS{
    "password",   "token",         "secret", "cookie",      "authorization",
    "api_key",    "private_key",   "assertion", "passwd",   "credential",
    "signing_key", "csrf",         "session"};

auto is_lower_hex(std::string_view text) noexcept -> bool {
  for (const char ch : text) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

auto is_all_zero_hex(std::string_view text) noexcept -> bool {
  for (const char ch : text) {
    if (ch != '0') {
      return false;
    }
  }
  return true;
}

auto hex_digit_value(char ch) noexcept -> int {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  return -1;
}

auto bytes_to_lower_hex(const unsigned char* data, std::size_t len) -> std::string {
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    const unsigned int byte = data[i];
    out.push_back(HEX_DIGITS[(byte >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[byte & 0x0FU]);
  }
  return out;
}

void append_json_string(std::string& out, std::string_view value) {
  out.push_back('"');
  for (const char ch : value) {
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
}

auto current_utc_iso8601() -> std::string {
  const auto now = std::chrono::system_clock::now();
  const auto secs = std::chrono::system_clock::to_time_t(now);
  const auto millis =
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  std::tm utc{};
  gmtime_r(&secs, &utc);
  std::array<char, 32> buf{};
  const auto written = std::snprintf(
      buf.data(), buf.size(), "%04d-%02d-%02dT%02d:%02d:%02d.%03lldZ", utc.tm_year + 1900,
      utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
      static_cast<long long>(millis < 0 ? 0 : millis));
  if (written <= 0) {
    return "1970-01-01T00:00:00.000Z";
  }
  return std::string{buf.data(), static_cast<std::size_t>(written)};
}

auto level_to_string(spdlog::level::level_enum level) noexcept -> std::string_view {
  switch (level) {
    case spdlog::level::trace:
      return "trace";
    case spdlog::level::debug:
      return "debug";
    case spdlog::level::info:
      return "info";
    case spdlog::level::warn:
      return "warn";
    case spdlog::level::err:
      return "error";
    case spdlog::level::critical:
      return "critical";
    case spdlog::level::off:
    case spdlog::level::n_levels:
      return "off";
  }
  return "info";
}

auto is_balanced_single_line_json_object(std::string_view text) noexcept -> bool {
  if (text.size() < 2 || text.front() != '{' || text.back() != '}') {
    return false;
  }
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch == '\n' || ch == '\r') {
      return false;
    }
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
      if (depth < 0 || (depth == 0 && i + 1 != text.size())) {
        return false;
      }
    }
  }
  return !in_string && !escaped && depth == 0;
}

class RawJsonLineFormatter final : public spdlog::formatter {
 public:
  void format(const spdlog::details::log_msg& msg, spdlog::memory_buf_t& dest) override {
    const std::string_view payload{msg.payload.data(), msg.payload.size()};
    if (is_balanced_single_line_json_object(payload)) {
      dest.append(payload.data(), payload.data() + payload.size());
      dest.push_back('\n');
      return;
    }
    const LogFields fields{
        .service = std::string{msg.logger_name.data(), msg.logger_name.size()},
        .trace_id = {},
        .span_id = {},
        .request_id = {},
        .extra = {},
    };
    const auto line = format_json_log_line(level_to_string(msg.level), payload, fields);
    dest.append(line.data(), line.data() + line.size());
    dest.push_back('\n');
  }

  [[nodiscard]] auto clone() const -> std::unique_ptr<spdlog::formatter> override {
    return std::make_unique<RawJsonLineFormatter>();
  }
};

}  // namespace

auto TraceContext::is_valid() const noexcept -> bool {
  return trace_id.size() == TRACE_ID_HEX_LENGTH && is_lower_hex(trace_id) &&
         !is_all_zero_hex(trace_id) && span_id.size() == SPAN_ID_HEX_LENGTH &&
         is_lower_hex(span_id) && !is_all_zero_hex(span_id);
}

auto TraceContext::format_traceparent() const -> std::string {
  std::string out;
  out.reserve(TRACEPARENT_LENGTH);
  out.append("00-");
  out.append(trace_id);
  out.push_back('-');
  out.append(span_id);
  out.push_back('-');
  const auto uflags = static_cast<unsigned int>(trace_flags);
  out.push_back(HEX_DIGITS[(uflags >> 4U) & 0x0FU]);
  out.push_back(HEX_DIGITS[uflags & 0x0FU]);
  return out;
}

auto parse_traceparent(std::string_view header) -> Result<TraceContext> {
  if (header.size() != TRACEPARENT_LENGTH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "traceparent must be exactly 55 characters"));
  }
  if (header[2] != '-' || header[35] != '-' || header[52] != '-') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "traceparent has invalid delimiter positions"));
  }
  if (header.substr(0, 2) != "00") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "traceparent version must be '00'"));
  }
  const auto trace_id = header.substr(3, TRACE_ID_HEX_LENGTH);
  const auto span_id = header.substr(36, SPAN_ID_HEX_LENGTH);
  const auto flags = header.substr(53, 2);
  if (!is_lower_hex(trace_id) || is_all_zero_hex(trace_id)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "traceparent trace_id must be 32 non-zero lowercase hex digits"));
  }
  if (!is_lower_hex(span_id) || is_all_zero_hex(span_id)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "traceparent span_id must be 16 non-zero lowercase hex digits"));
  }
  const int hi = hex_digit_value(flags[0]);
  const int lo = hex_digit_value(flags[1]);
  if (hi < 0 || lo < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "traceparent flags must be 2 lowercase hex digits"));
  }
  const auto uhi = static_cast<unsigned int>(hi);
  const auto ulo = static_cast<unsigned int>(lo);
  return TraceContext{
      .trace_id = std::string{trace_id},
      .span_id = std::string{span_id},
      .trace_flags = static_cast<std::uint8_t>((uhi << 4U) | ulo),
  };
}

auto generate_trace_context(bool sampled) -> Result<TraceContext> {
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  std::array<unsigned char, 16> trace_bytes{};
  std::array<unsigned char, 8> span_bytes{};
  do {
    randombytes_buf(trace_bytes.data(), trace_bytes.size());
  } while (sodium_is_zero(trace_bytes.data(), trace_bytes.size()) == 1);
  do {
    randombytes_buf(span_bytes.data(), span_bytes.size());
  } while (sodium_is_zero(span_bytes.data(), span_bytes.size()) == 1);

  return TraceContext{
      .trace_id = bytes_to_lower_hex(trace_bytes.data(), trace_bytes.size()),
      .span_id = bytes_to_lower_hex(span_bytes.data(), span_bytes.size()),
      .trace_flags = static_cast<std::uint8_t>(sampled ? 0x01U : 0x00U),
  };
}

auto is_redacted_key(std::string_view key) noexcept -> bool {
  auto normalize = [](char ch) noexcept -> char {
    if (ch == '-') {
      return '_';
    }
    return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  };
  for (const auto stem : REDACTED_KEY_STEMS) {
    if (stem.size() > key.size()) {
      continue;
    }
    for (std::size_t start = 0; start <= key.size() - stem.size(); ++start) {
      bool matched = true;
      for (std::size_t i = 0; i < stem.size(); ++i) {
        if (normalize(key[start + i]) != stem[i]) {
          matched = false;
          break;
        }
      }
      if (matched) {
        return true;
      }
    }
  }
  return false;
}

auto format_json_log_line(std::string_view level, std::string_view message,
                          const LogFields& fields, std::string_view timestamp_iso8601)
    -> std::string {
  const auto ts =
      timestamp_iso8601.empty() ? current_utc_iso8601() : std::string{timestamp_iso8601};
  std::string out;
  out.reserve(256);
  out.append("{\"ts\":");
  append_json_string(out, ts);
  out.append(",\"level\":");
  append_json_string(out, level);
  out.append(",\"service\":");
  append_json_string(out, fields.service);
  out.append(",\"trace_id\":");
  append_json_string(out, fields.trace_id);
  out.append(",\"span_id\":");
  append_json_string(out, fields.span_id);
  out.append(",\"request_id\":");
  append_json_string(out, fields.request_id);
  out.append(",\"msg\":");
  append_json_string(out, message);
  for (const auto& [key, value] : fields.extra) {
    out.push_back(',');
    append_json_string(out, key);
    out.push_back(':');
    if (is_redacted_key(key)) {
      append_json_string(out, "[REDACTED]");
    } else {
      append_json_string(out, value);
    }
  }
  out.push_back('}');
  return out;
}

auto make_json_logger(std::string service_name, std::shared_ptr<spdlog::sinks::sink> sink)
    -> std::shared_ptr<spdlog::logger> {
  auto logger = std::make_shared<spdlog::logger>(std::move(service_name), std::move(sink));
  logger->set_formatter(std::make_unique<RawJsonLineFormatter>());
  logger->set_level(spdlog::level::trace);
  return logger;
}

void log_json(spdlog::logger& logger, spdlog::level::level_enum level, std::string_view message,
              const LogFields& fields) {
  if (!logger.should_log(level)) {
    return;
  }
  const auto line = format_json_log_line(level_to_string(level), message, fields);
  logger.log(level, "{}", line);
}

SpanQueue::SpanQueue(std::size_t capacity) : capacity_(capacity) {
  if (capacity_ == 0) {
    throw std::invalid_argument("SpanQueue capacity must be >= 1");
  }
}

auto SpanQueue::try_push(SpanRecord span) -> bool {
  std::unique_lock<std::mutex> lock{mutex_, std::try_to_lock};
  if (!lock.owns_lock() || queue_.size() >= capacity_) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  queue_.push_back(std::move(span));
  return true;
}

auto SpanQueue::try_pop() -> std::optional<SpanRecord> {
  std::lock_guard<std::mutex> lock{mutex_};
  if (queue_.empty()) {
    return std::nullopt;
  }
  auto item = std::move(queue_.front());
  queue_.pop_front();
  return item;
}

auto SpanQueue::size() const -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  return queue_.size();
}

auto SpanQueue::capacity() const noexcept -> std::size_t { return capacity_; }

auto SpanQueue::dropped_count() const noexcept -> std::uint64_t {
  return dropped_.load(std::memory_order_relaxed);
}

}  // namespace cms::obs
