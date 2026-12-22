#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <spdlog/logger.h>
#include <spdlog/sinks/sink.h>

#include <cms/error.hpp>

namespace cms::obs {

inline constexpr std::size_t DEFAULT_SPAN_QUEUE_CAPACITY = 4096;
inline constexpr std::size_t TRACE_ID_HEX_LENGTH = 32;
inline constexpr std::size_t SPAN_ID_HEX_LENGTH = 16;

/// @brief Validated W3C Trace Context v00 identifiers.
struct TraceContext {
  std::string trace_id;
  std::string span_id;
  std::uint8_t trace_flags{1};

  /// @brief Checks format and non-zero invariants on trace_id and span_id.
  /// @return True when valid W3C v00 context.
  [[nodiscard]] auto is_valid() const noexcept -> bool;

  /// @brief Formats as "00-<32-hex>-<16-hex>-<2-hex>".
  /// @return W3C traceparent header string.
  [[nodiscard]] auto format_traceparent() const -> std::string;
};

/// @brief Parses a strict W3C v00 traceparent header rejecting all-zero IDs.
/// @param header Header value.
/// @return Parsed TraceContext or invalid_argument error.
[[nodiscard]] auto parse_traceparent(std::string_view header) -> Result<TraceContext>;

/// @brief Generates a random valid W3C trace context using libsodium CSPRNG.
/// @param sampled Whether to set the sampled flag bit (0x01).
/// @return Generated TraceContext or unavailable error.
[[nodiscard]] auto generate_trace_context(bool sampled = true) -> Result<TraceContext>;

/// @brief Structured context fields emitted in single-line JSON logs.
struct LogFields {
  std::string service;
  std::string trace_id;
  std::string span_id;
  std::string request_id;
  std::vector<std::pair<std::string, std::string>> extra;
};

/// @brief Checks case-insensitively whether a field key carries sensitive material.
/// @param key Log attribute key.
/// @return True if its value must be redacted.
[[nodiscard]] auto is_redacted_key(std::string_view key) noexcept -> bool;

/// @brief Formats a single-line JSON log record with sensitive keys redacted.
/// @param level Log severity name.
/// @param message Log message text.
/// @param fields Structured correlation and extra fields.
/// @param timestamp_iso8601 Optional explicit UTC timestamp; uses current UTC time when empty.
/// @return Single-line JSON object string without trailing newline.
[[nodiscard]] auto format_json_log_line(std::string_view level, std::string_view message,
                                        const LogFields& fields,
                                        std::string_view timestamp_iso8601 = "") -> std::string;

/// @brief Creates a spdlog logger emitting raw single-line JSON records to the provided sink.
/// @param service_name Logger name identifying the emitting service.
/// @param sink Destination spdlog sink.
/// @return Configured spdlog logger.
[[nodiscard]] auto make_json_logger(std::string service_name,
                                    std::shared_ptr<spdlog::sinks::sink> sink)
    -> std::shared_ptr<spdlog::logger>;

/// @brief Emits a structured, redacted single-line JSON log entry through a logger created by make_json_logger().
/// @param logger Target spdlog logger.
/// @param level Severity level.
/// @param message Log message.
/// @param fields Correlation and extra key-value fields.
void log_json(spdlog::logger& logger, spdlog::level::level_enum level, std::string_view message,
              const LogFields& fields);

/// @brief Lightweight span record queued for non-blocking background telemetry export.
struct SpanRecord {
  std::string name;
  std::string trace_id;
  std::string span_id;
  std::string parent_span_id;
  std::int64_t start_unix_ns{0};
  std::int64_t end_unix_ns{0};
  bool ok{true};
};

/// @brief Bounded non-blocking span queue that drops new spans and counts drops when full.
class SpanQueue {
 public:
  /// @brief Initializes a bounded queue with the given capacity.
  /// @param capacity Maximum buffered spans (must be >= 1).
  explicit SpanQueue(std::size_t capacity = DEFAULT_SPAN_QUEUE_CAPACITY);

  SpanQueue(const SpanQueue&) = delete;
  auto operator=(const SpanQueue&) -> SpanQueue& = delete;
  SpanQueue(SpanQueue&&) = delete;
  auto operator=(SpanQueue&&) -> SpanQueue& = delete;
  ~SpanQueue() = default;

  /// @brief Enqueues a span without blocking; drops and increments dropped_count() if full.
  /// @param span Span record to buffer.
  /// @return True when enqueued, false when dropped.
  [[nodiscard]] auto try_push(SpanRecord span) -> bool;

  /// @brief Removes and returns the oldest queued span if available.
  /// @return Span record or std::nullopt when empty.
  [[nodiscard]] auto try_pop() -> std::optional<SpanRecord>;

  /// @brief Current number of queued spans.
  /// @return Queue occupancy.
  [[nodiscard]] auto size() const -> std::size_t;

  /// @brief Maximum number of spans the queue can hold.
  /// @return Configured capacity.
  [[nodiscard]] auto capacity() const noexcept -> std::size_t;

  /// @brief Total number of spans dropped due to queue saturation.
  /// @return Monotonic drop counter.
  [[nodiscard]] auto dropped_count() const noexcept -> std::uint64_t;

 private:
  std::size_t capacity_;
  mutable std::mutex mutex_;
  std::deque<SpanRecord> queue_;
  std::atomic<std::uint64_t> dropped_{0};
};

}  // namespace cms::obs
