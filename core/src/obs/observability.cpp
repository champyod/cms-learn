#include <cms/obs/observability.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <curl/curl.h>
#include <sodium.h>
#include <spdlog/logger.h>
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
  logger.log(level, spdlog::string_view_t{line.data(), line.size()});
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

auto SpanQueue::push_drop_oldest(SpanRecord span) -> bool {
  std::lock_guard<std::mutex> lock{mutex_};
  bool evicted = false;
  if (queue_.size() >= capacity_) {
    queue_.pop_front();
    dropped_.fetch_add(1, std::memory_order_relaxed);
    evicted = true;
  }
  queue_.push_back(std::move(span));
  return !evicted;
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

auto SpanQueue::drain(std::size_t max_items) -> std::vector<SpanRecord> {
  std::vector<SpanRecord> out;
  std::lock_guard<std::mutex> lock{mutex_};
  const auto count = std::min(max_items, queue_.size());
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    out.push_back(std::move(queue_.front()));
    queue_.pop_front();
  }
  return out;
}

auto SpanQueue::size() const -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  return queue_.size();
}

auto SpanQueue::capacity() const noexcept -> std::size_t { return capacity_; }

auto SpanQueue::dropped_count() const noexcept -> std::uint64_t {
  return dropped_.load(std::memory_order_relaxed);
}

RedMetrics::RedMetrics(std::size_t max_series) : max_series_(max_series == 0 ? 1 : max_series) {}

void RedMetrics::record(std::string_view operation, double duration_ms, bool is_error) {
  std::lock_guard<std::mutex> lock{mutex_};
  for (auto& entry : entries_) {
    if (entry.operation == operation) {
      entry.requests += 1;
      if (is_error) {
        entry.errors += 1;
      }
      entry.duration_sum_ms += duration_ms >= 0.0 ? duration_ms : 0.0;
      entry.duration_count += 1;
      return;
    }
  }
  if (entries_.size() >= max_series_) {
    dropped_series_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  entries_.push_back(SnapshotEntry{
      .operation = std::string{operation},
      .requests = 1,
      .errors = is_error ? 1U : 0U,
      .duration_sum_ms = duration_ms >= 0.0 ? duration_ms : 0.0,
      .duration_count = 1,
  });
}

auto RedMetrics::snapshot() const -> std::vector<SnapshotEntry> {
  std::lock_guard<std::mutex> lock{mutex_};
  return entries_;
}

auto RedMetrics::dropped_series_count() const noexcept -> std::uint64_t {
  return dropped_series_.load(std::memory_order_relaxed);
}

namespace {

auto ensure_curl_init() -> bool {
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, []() { ok = (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK); });
  return ok;
}

auto trim_trailing_slashes(std::string url) -> std::string {
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }
  return url;
}

auto hex_to_bytes(std::string_view hex, std::size_t expected_bytes) -> std::string {
  if (hex.size() != expected_bytes * 2) {
    return {};
  }
  std::string out;
  out.reserve(expected_bytes);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = hex_digit_value(hex[i]);
    const int lo = hex_digit_value(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      return {};
    }
    const auto uhi = static_cast<unsigned int>(hi);
    const auto ulo = static_cast<unsigned int>(lo);
    out.push_back(static_cast<char>((uhi << 4U) | ulo));
  }
  return out;
}

void pb_write_varint(std::string& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<char>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<char>(value));
}

void pb_write_tag(std::string& out, std::uint32_t field_number, std::uint32_t wire_type) {
  pb_write_varint(out, (static_cast<std::uint64_t>(field_number) << 3U) | wire_type);
}

void pb_write_fixed64(std::string& out, std::uint64_t value) {
  for (unsigned shift = 0; shift < 64; shift += 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xFFU));
  }
}

void pb_write_double(std::string& out, std::uint32_t field_number, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  pb_write_tag(out, field_number, 1);
  pb_write_fixed64(out, bits);
}

void pb_write_fixed64_field(std::string& out, std::uint32_t field_number, std::uint64_t value) {
  pb_write_tag(out, field_number, 1);
  pb_write_fixed64(out, value);
}

void pb_write_bytes(std::string& out, std::uint32_t field_number, std::string_view value) {
  pb_write_tag(out, field_number, 2);
  pb_write_varint(out, value.size());
  out.append(value);
}

void pb_write_varint_field(std::string& out, std::uint32_t field_number, std::uint64_t value) {
  pb_write_tag(out, field_number, 0);
  pb_write_varint(out, value);
}

auto pb_make_key_value_string(std::string_view key, std::string_view val) -> std::string {
  std::string any_val;
  pb_write_bytes(any_val, 1, val);
  std::string kv;
  pb_write_bytes(kv, 1, key);
  pb_write_bytes(kv, 2, any_val);
  return kv;
}

auto pb_make_resource(std::string_view service_name) -> std::string {
  std::string res;
  pb_write_bytes(res, 1, pb_make_key_value_string("service.name", service_name));
  return res;
}

auto pb_make_number_datapoint_int(std::int64_t time_ns, std::uint64_t value,
                                  std::string_view op_label) -> std::string {
  std::string dp;
  pb_write_fixed64_field(dp, 3, static_cast<std::uint64_t>(time_ns));
  pb_write_fixed64_field(dp, 6, value);
  if (!op_label.empty()) {
    pb_write_bytes(dp, 7, pb_make_key_value_string("operation", op_label));
  }
  return dp;
}

auto pb_make_number_datapoint_double(std::int64_t time_ns, double value,
                                     std::string_view op_label) -> std::string {
  std::string dp;
  pb_write_fixed64_field(dp, 3, static_cast<std::uint64_t>(time_ns));
  pb_write_double(dp, 4, value);
  if (!op_label.empty()) {
    pb_write_bytes(dp, 7, pb_make_key_value_string("operation", op_label));
  }
  return dp;
}

auto discard_curl_body(char* /*ptr*/, std::size_t size, std::size_t nmemb, void* /*userdata*/)
    -> std::size_t {
  return size * nmemb;
}

auto now_unix_nanos() -> std::int64_t {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

}  // namespace

auto validate_otlp_config(const OtlpExporterConfig& config) -> Result<void> {
  std::string errors;
  auto add = [&errors](std::string_view issue) {
    if (!errors.empty()) {
      errors.append("; ");
    }
    errors.append(issue);
  };
  if (config.service_name.empty()) {
    add("service_name is missing");
  }
  if (config.endpoint.empty()) {
    add("endpoint is missing");
  } else if (!config.endpoint.starts_with("http://") && !config.endpoint.starts_with("https://")) {
    add("endpoint must start with http:// or https://");
  } else {
    for (const char ch : config.endpoint) {
      const auto byte = static_cast<unsigned char>(ch);
      if (byte <= 0x20U || byte == 0x7FU) {
        add("endpoint must not contain whitespace or control characters");
        break;
      }
    }
  }
  if (config.max_batch_size == 0) {
    add("max_batch_size must be >= 1");
  }
  if (config.queue_capacity == 0) {
    add("queue_capacity must be >= 1");
  }
  if (config.flush_interval.count() <= 0) {
    add("flush_interval must be >= 1ms");
  }
  if (config.request_timeout.count() <= 0) {
    add("request_timeout must be >= 1ms");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid OTLP exporter config: " + errors));
  }
  return {};
}

auto OtlpExporterConfig::from_env(std::string_view service_name)
    -> Result<std::optional<OtlpExporterConfig>> {
  const char* raw = std::getenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  if (raw == nullptr || raw[0] == '\0') {
    return std::optional<OtlpExporterConfig>{std::nullopt};
  }
  OtlpExporterConfig cfg;
  cfg.endpoint = std::string{raw};
  cfg.service_name = std::string{service_name};
  if (auto valid = validate_otlp_config(cfg); !valid) {
    return std::unexpected(valid.error());
  }
  return std::optional<OtlpExporterConfig>{std::move(cfg)};
}

auto start_otlp_http_exporter_from_env(std::string_view service_name)
    -> Result<std::shared_ptr<OtlpHttpExporter>> {
  auto config = OtlpExporterConfig::from_env(service_name);
  if (!config) {
    return std::unexpected(config.error());
  }
  if (!config->has_value()) {
    return std::shared_ptr<OtlpHttpExporter>{};
  }
  auto exporter = std::make_shared<OtlpHttpExporter>(std::move(**config));
  exporter->start();
  return exporter;
}

void stop_otlp_http_exporter(const std::shared_ptr<OtlpHttpExporter>& exporter) noexcept {
  if (exporter != nullptr) {
    exporter->stop();
  }
}

auto encode_otlp_traces_protobuf(std::string_view service_name,
                                 std::span<const SpanRecord> spans) -> std::string {
  std::string scope_spans;
  std::string scope;
  pb_write_bytes(scope, 1, "cms.obs");
  pb_write_bytes(scope_spans, 1, scope);

  for (const auto& span : spans) {
    std::string pb_span;
    const auto trace_raw = hex_to_bytes(span.trace_id, 16);
    const auto span_raw = hex_to_bytes(span.span_id, 8);
    const auto parent_raw = hex_to_bytes(span.parent_span_id, 8);
    if (!trace_raw.empty()) {
      pb_write_bytes(pb_span, 1, trace_raw);
    }
    if (!span_raw.empty()) {
      pb_write_bytes(pb_span, 2, span_raw);
    }
    if (!parent_raw.empty()) {
      pb_write_bytes(pb_span, 4, parent_raw);
    }
    pb_write_bytes(pb_span, 5, span.name);
    pb_write_varint_field(pb_span, 6, 1);
    pb_write_fixed64_field(pb_span, 7, static_cast<std::uint64_t>(std::max<std::int64_t>(0, span.start_unix_ns)));
    pb_write_fixed64_field(pb_span, 8, static_cast<std::uint64_t>(std::max<std::int64_t>(0, span.end_unix_ns)));
    std::string status;
    pb_write_varint_field(status, 3, span.ok ? 1 : 2);
    pb_write_bytes(pb_span, 15, status);
    pb_write_bytes(scope_spans, 2, pb_span);
  }

  std::string res_spans;
  pb_write_bytes(res_spans, 1, pb_make_resource(service_name));
  pb_write_bytes(res_spans, 2, scope_spans);

  std::string request;
  pb_write_bytes(request, 1, res_spans);
  return request;
}

auto encode_otlp_metrics_protobuf(std::string_view service_name,
                                  std::span<const RedMetrics::SnapshotEntry> metrics,
                                  std::uint64_t dropped_spans,
                                  std::int64_t now_unix_ns) -> std::string {
  std::string scope_metrics;
  std::string scope;
  pb_write_bytes(scope, 1, "cms.obs");
  pb_write_bytes(scope_metrics, 1, scope);

  auto add_monotonic_sum = [&scope_metrics](std::string_view name, std::string_view unit,
                                            const std::vector<std::string>& datapoints) {
    if (datapoints.empty()) {
      return;
    }
    std::string sum;
    for (const auto& dp : datapoints) {
      pb_write_bytes(sum, 1, dp);
    }
    pb_write_varint_field(sum, 2, 2);
    pb_write_varint_field(sum, 3, 1);
    std::string metric;
    pb_write_bytes(metric, 1, name);
    pb_write_bytes(metric, 3, unit);
    pb_write_bytes(metric, 7, sum);
    pb_write_bytes(scope_metrics, 2, metric);
  };

  std::vector<std::string> req_dps;
  std::vector<std::string> err_dps;
  std::vector<std::string> dur_dps;
  req_dps.reserve(metrics.size());
  err_dps.reserve(metrics.size());
  dur_dps.reserve(metrics.size());
  for (const auto& entry : metrics) {
    req_dps.push_back(pb_make_number_datapoint_int(now_unix_ns, entry.requests, entry.operation));
    err_dps.push_back(pb_make_number_datapoint_int(now_unix_ns, entry.errors, entry.operation));
    dur_dps.push_back(
        pb_make_number_datapoint_double(now_unix_ns, entry.duration_sum_ms, entry.operation));
  }
  add_monotonic_sum("cms_requests_total", "1", req_dps);
  add_monotonic_sum("cms_errors_total", "1", err_dps);
  add_monotonic_sum("cms_request_duration_ms_sum", "ms", dur_dps);

  add_monotonic_sum("cms_otlp_dropped_spans_total", "1",
                    {pb_make_number_datapoint_int(now_unix_ns, dropped_spans, "")});

  std::string res_metrics;
  pb_write_bytes(res_metrics, 1, pb_make_resource(service_name));
  pb_write_bytes(res_metrics, 2, scope_metrics);

  std::string request;
  pb_write_bytes(request, 1, res_metrics);
  return request;
}

OtlpHttpExporter::OtlpHttpExporter(OtlpExporterConfig config)
    : config_(std::move(config)),
      traces_url_(trim_trailing_slashes(config_.endpoint) + "/v1/traces"),
      metrics_url_(trim_trailing_slashes(config_.endpoint) + "/v1/metrics"),
      queue_(config_.queue_capacity == 0 ? 1 : config_.queue_capacity),
      metrics_(config_.max_metric_series == 0 ? 1 : config_.max_metric_series) {}

OtlpHttpExporter::~OtlpHttpExporter() { stop(); }

auto OtlpHttpExporter::record_span(SpanRecord span) -> bool {
  return queue_.push_drop_oldest(std::move(span));
}

void OtlpHttpExporter::record_request(std::string_view operation, double duration_ms,
                                      bool is_error) {
  metrics_.record(operation, duration_ms, is_error);
}

void OtlpHttpExporter::start() {
  bool expected = false;
  if (!running_.compare_exchange_strong(expected, true)) {
    return;
  }
  worker_ = std::thread([this]() {
    while (running_.load(std::memory_order_relaxed)) {
      {
        std::unique_lock<std::mutex> lock{wake_mutex_};
        wake_cv_.wait_for(lock, config_.flush_interval,
                          [this]() { return !running_.load(std::memory_order_relaxed); });
      }
      static_cast<void>(flush_once());
    }
  });
}

void OtlpHttpExporter::stop() {
  if (!running_.exchange(false)) {
    return;
  }
  wake_cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
  static_cast<void>(flush_once());
}

auto OtlpHttpExporter::post_protobuf(const std::string& url, const std::string& body)
    -> Result<void> {
  if (!ensure_curl_init()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libcurl init failed"));
  }
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "curl_easy_init failed"));
  }
  curl_slist* headers = nullptr;
  headers = curl_slist_append(headers, "Content-Type: application/x-protobuf");
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_POST, 1L);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_curl_body);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(config_.request_timeout.count()));
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(config_.request_timeout.count()));
  const CURLcode rc = curl_easy_perform(curl);
  long http_code = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);
  if (rc != CURLE_OK) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    std::string{"OTLP/HTTP export failed: "} + curl_easy_strerror(rc)));
  }
  if (http_code < 200 || http_code >= 300) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable, "OTLP/HTTP collector returned HTTP " + std::to_string(http_code)));
  }
  return {};
}

auto OtlpHttpExporter::flush_once() -> Result<void> {
  if (auto valid = validate_otlp_config(config_); !valid) {
    return std::unexpected(valid.error());
  }
  Result<void> first_error;
  const auto spans = queue_.drain(config_.max_batch_size);
  if (!spans.empty()) {
    const auto trace_payload = encode_otlp_traces_protobuf(config_.service_name, spans);
    auto sent = post_protobuf(traces_url_, trace_payload);
    if (sent) {
      exported_spans_.fetch_add(spans.size(), std::memory_order_relaxed);
      exported_batches_.fetch_add(1, std::memory_order_relaxed);
    } else {
      export_failures_.fetch_add(1, std::memory_order_relaxed);
      first_error = sent;
    }
  }
  const auto metric_snap = metrics_.snapshot();
  const auto dropped = queue_.dropped_count();
  if (!metric_snap.empty() || dropped > 0) {
    const auto metric_payload =
        encode_otlp_metrics_protobuf(config_.service_name, metric_snap, dropped, now_unix_nanos());
    auto sent = post_protobuf(metrics_url_, metric_payload);
    if (sent) {
      exported_batches_.fetch_add(1, std::memory_order_relaxed);
    } else {
      export_failures_.fetch_add(1, std::memory_order_relaxed);
      if (first_error) {
        first_error = sent;
      }
    }
  }
  return first_error;
}

auto OtlpHttpExporter::stats() const noexcept -> OtlpExporterStats {
  return OtlpExporterStats{
      .exported_spans = exported_spans_.load(std::memory_order_relaxed),
      .exported_batches = exported_batches_.load(std::memory_order_relaxed),
      .export_failures = export_failures_.load(std::memory_order_relaxed),
      .dropped_spans = queue_.dropped_count(),
  };
}

}  // namespace cms::obs
