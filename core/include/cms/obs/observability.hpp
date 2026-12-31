#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace spdlog {
class logger;
namespace sinks {
class sink;
}
namespace level {
enum level_enum : int;
}
}  // namespace spdlog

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

  /// @brief Enqueues a span without blocking, evicting the oldest entry if full and incrementing dropped_count().
  /// @param span Span record to buffer.
  /// @return True when enqueued without eviction, false when the oldest span was dropped.
  auto push_drop_oldest(SpanRecord span) -> bool;

  /// @brief Removes and returns the oldest queued span if available.
  /// @return Span record or std::nullopt when empty.
  [[nodiscard]] auto try_pop() -> std::optional<SpanRecord>;

  /// @brief Atomically drains up to @p max_items oldest queued spans.
  /// @param max_items Maximum number of spans to pop.
  /// @return Vector of drained spans in FIFO order.
  [[nodiscard]] auto drain(std::size_t max_items) -> std::vector<SpanRecord>;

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

/// @brief Bounded thread-safe RED metrics registry (requests, errors, duration) per operation.
class RedMetrics {
 public:
  struct SnapshotEntry {
    std::string operation;
    std::uint64_t requests{0};
    std::uint64_t errors{0};
    double duration_sum_ms{0.0};
    std::uint64_t duration_count{0};
  };

  /// @brief Constructs a registry capping distinct operation labels at @p max_series.
  explicit RedMetrics(std::size_t max_series = 256);

  /// @brief Records one completed request sample.
  void record(std::string_view operation, double duration_ms, bool is_error);

  /// @brief Returns a cumulative snapshot of all tracked series.
  [[nodiscard]] auto snapshot() const -> std::vector<SnapshotEntry>;

  /// @brief Number of new series rejected because max_series was reached.
  [[nodiscard]] auto dropped_series_count() const noexcept -> std::uint64_t;

 private:
  std::size_t max_series_;
  mutable std::mutex mutex_;
  std::vector<SnapshotEntry> entries_;
  std::atomic<std::uint64_t> dropped_series_{0};
};

/// @brief Configuration for the thin libcurl-backed OTLP/HTTP protobuf exporter.
struct OtlpExporterConfig {
  std::string endpoint{};
  std::string service_name{};
  std::size_t max_batch_size{256};
  std::size_t queue_capacity{DEFAULT_SPAN_QUEUE_CAPACITY};
  std::size_t max_metric_series{256};
  std::chrono::milliseconds flush_interval{1000};
  std::chrono::milliseconds request_timeout{2000};

  /// @brief Loads endpoint from OTEL_EXPORTER_OTLP_ENDPOINT; returns std::nullopt when unset or empty.
  [[nodiscard]] static auto from_env(std::string_view service_name)
      -> Result<std::optional<OtlpExporterConfig>>;
};

/// @brief Validates OtlpExporterConfig failing loudly on malformed URL or invalid bounds.
[[nodiscard]] auto validate_otlp_config(const OtlpExporterConfig& config) -> Result<void>;

/// @brief Encodes spans as an OTLP ExportTraceServiceRequest protobuf payload.
[[nodiscard]] auto encode_otlp_traces_protobuf(std::string_view service_name,
                                               std::span<const SpanRecord> spans) -> std::string;

/// @brief Encodes RED metrics and dropped-span counter as an OTLP ExportMetricsServiceRequest protobuf payload.
[[nodiscard]] auto encode_otlp_metrics_protobuf(
    std::string_view service_name,
    std::span<const RedMetrics::SnapshotEntry> metrics,
    std::uint64_t dropped_spans,
    std::int64_t now_unix_ns) -> std::string;

/// @brief Snapshot of OTLP exporter delivery and drop counters.
struct OtlpExporterStats {
  std::uint64_t exported_spans{0};
  std::uint64_t exported_batches{0};
  std::uint64_t export_failures{0};
  std::uint64_t dropped_spans{0};
};

/// @brief Non-blocking OTLP/HTTP protobuf exporter draining a bounded drop-oldest SpanQueue and RedMetrics.
class OtlpHttpExporter {
 public:
  /// @brief Initializes an exporter with validated config.
  explicit OtlpHttpExporter(OtlpExporterConfig config);
  ~OtlpHttpExporter();

  OtlpHttpExporter(const OtlpHttpExporter&) = delete;
  auto operator=(const OtlpHttpExporter&) -> OtlpHttpExporter& = delete;
  OtlpHttpExporter(OtlpHttpExporter&&) = delete;
  auto operator=(OtlpHttpExporter&&) -> OtlpHttpExporter& = delete;

  /// @brief Enqueues a span using bounded drop-oldest semantics (never blocks).
  auto record_span(SpanRecord span) -> bool;

  /// @brief Records one RED metric sample for @p operation.
  void record_request(std::string_view operation, double duration_ms, bool is_error);

  /// @brief Starts the background flush thread.
  void start();

  /// @brief Stops the background flush thread and attempts one final flush.
  void stop();

  /// @brief Drains up to max_batch_size spans and exports traces and RED metrics via HTTP POST.
  [[nodiscard]] auto flush_once() -> Result<void>;

  /// @brief Current exporter counters.
  [[nodiscard]] auto stats() const noexcept -> OtlpExporterStats;

  /// @brief Direct access to the underlying span queue.
  [[nodiscard]] auto span_queue() noexcept -> SpanQueue& { return queue_; }

  /// @brief Direct access to the underlying RED metrics registry.
  [[nodiscard]] auto metrics() noexcept -> RedMetrics& { return metrics_; }

 private:
  [[nodiscard]] auto post_protobuf(const std::string& url, const std::string& body) -> Result<void>;

  OtlpExporterConfig config_;
  std::string traces_url_;
  std::string metrics_url_;
  SpanQueue queue_;
  RedMetrics metrics_;
  std::mutex wake_mutex_;
  std::condition_variable wake_cv_;
  std::atomic<bool> running_{false};
  std::thread worker_;
  std::atomic<std::uint64_t> exported_spans_{0};
  std::atomic<std::uint64_t> exported_batches_{0};
  std::atomic<std::uint64_t> export_failures_{0};
};

/// @brief Builds and starts an OtlpHttpExporter from OTEL_EXPORTER_OTLP_ENDPOINT.
/// @param service_name Resource service.name attached to exported spans and metrics.
/// @return Started exporter, an empty shared_ptr when the endpoint env is unset, or config error.
///
/// Service main usage: assign the returned pointer to RpcServerConfig.exporter, and on shutdown
/// call stop_otlp_http_exporter(exporter) after stopping the server.
[[nodiscard]] auto start_otlp_http_exporter_from_env(std::string_view service_name)
    -> Result<std::shared_ptr<OtlpHttpExporter>>;

/// @brief Stops an exporter returned by start_otlp_http_exporter_from_env; safe when null.
void stop_otlp_http_exporter(const std::shared_ptr<OtlpHttpExporter>& exporter) noexcept;

}  // namespace cms::obs
