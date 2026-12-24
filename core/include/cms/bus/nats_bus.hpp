#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::bus {

inline constexpr std::string_view HEADER_MSG_ID = "Nats-Msg-Id";
inline constexpr std::string_view HEADER_TRACEPARENT = "traceparent";
inline constexpr std::string_view HEADER_REQUEST_ID = "x-request-id";
inline constexpr std::string_view HEADER_PROTO_TYPE = "x-cms-proto-type";
inline constexpr std::string_view DLQ_SUBJECT_PREFIX = "cms.dlq.";
inline constexpr std::string_view DLQ_PROTO_TYPE = "cms.v1.DeadLetterEnvelope";
inline constexpr std::size_t EXPECTED_STREAM_COUNT = 7;

/// @brief Consumer default policy read from deploy/nats/streams.json.
struct ConsumerDefaults {
  std::string durable_name;
  std::string ack_policy;
  std::int64_t ack_wait_ns{0};
  std::int64_t in_progress_heartbeat_ns{0};
  std::int32_t max_deliver{0};
  std::int32_t max_ack_pending{0};
  std::string filter_subject;
  std::string dlq_subject;
};

/// @brief JetStream stream contract entry read from deploy/nats/streams.json.
struct StreamSpec {
  std::string name;
  std::vector<std::string> subjects;
  std::string retention;
  std::string discard;
  bool allow_rollup_hdrs{true};
  std::vector<std::string> payload_proto_types;
  ConsumerDefaults consumer_defaults;
};

/// @brief Parsed and validated JetStream stream topology manifest.
struct StreamsManifest {
  std::int32_t schema_version{0};
  std::vector<std::string> required_headers;
  std::vector<StreamSpec> streams;
};

/// @brief Mandatory wire-framing headers carried with raw protobuf NATS payloads.
struct MessageHeaders {
  std::string msg_id;
  std::string traceparent;
  std::string request_id;
  std::string proto_type;
};

/// @brief Pending transactional-outbox event processed by OutboxRelay.
struct OutboxEntry {
  std::string id;
  std::string stream_name;
  std::string subject;
  std::string proto_type;
  std::vector<std::uint8_t> payload;
  std::string request_id;
  std::string traceparent;
  std::int32_t attempts{0};
  std::int64_t next_attempt_epoch_ms{0};
  std::string last_error;
  bool published{false};
  bool dead_lettered{false};
};

/// @brief Retry and DLQ threshold configuration for OutboxRelay.
struct RelayPolicy {
  std::int32_t max_deliver{3};
  std::int64_t base_backoff_ms{500};
  std::int64_t max_backoff_ms{30000};
};

/// @brief State transition outcome returned by OutboxRelay::process_one().
enum class RelayOutcome : std::uint8_t {
  skipped = 0,
  published = 1,
  retry_scheduled = 2,
  dead_lettered = 3,
  dlq_failed = 4,
};

/// @brief Abstract NATS publish seam used by OutboxRelay and unit tests.
class BusPublisher {
 public:
  virtual ~BusPublisher() = default;

  /// @brief Publishes raw payload bytes with wire-framing headers to a JetStream subject.
  /// @param subject Destination NATS subject.
  /// @param headers Mandatory wire headers.
  /// @param payload Raw serialized protobuf payload bytes.
  /// @return Success or error describing the publish failure.
  [[nodiscard]] virtual auto publish(
      std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> payload) -> Result<void> = 0;
};

/// @brief Parses and validates a streams.json manifest text against Wave 0 invariants.
/// @param json_text Contents of deploy/nats/streams.json.
/// @return Validated StreamsManifest or invalid_argument error.
[[nodiscard]] auto parse_streams_manifest(std::string_view json_text) -> Result<StreamsManifest>;

/// @brief Loads, parses, and validates a streams.json manifest file from disk.
/// @param path Filesystem path to streams.json.
/// @return Validated StreamsManifest or error.
[[nodiscard]] auto load_streams_manifest(std::string_view path) -> Result<StreamsManifest>;

/// @brief Validates and builds the four mandatory wire-framing headers.
/// @param headers Header values to encode.
/// @return Ordered header pairs or invalid_argument error naming missing or invalid fields.
[[nodiscard]] auto build_wire_headers(const MessageHeaders& headers)
    -> Result<std::vector<std::pair<std::string, std::string>>>;

/// @brief Validates raw incoming NATS headers and returns the structured MessageHeaders.
/// @param headers Header pairs from a received message.
/// @return Validated MessageHeaders or invalid_argument error.
[[nodiscard]] auto validate_wire_headers(
    std::span<const std::pair<std::string, std::string>> headers) -> Result<MessageHeaders>;

/// @brief Calculates the InProgress heartbeat interval as ack_wait_ns / 3.
/// @param ack_wait_ns Consumer ack wait duration in nanoseconds (>= 3).
/// @return Heartbeat interval in nanoseconds or invalid_argument error.
[[nodiscard]] auto heartbeat_interval_ns(std::int64_t ack_wait_ns) -> Result<std::int64_t>;

/// @brief Derives the dead-letter subject for a JetStream stream name.
/// @param stream_name Stream name such as "CMS_JUDGE_JOBS".
/// @return Subject under "cms.dlq." or invalid_argument error.
[[nodiscard]] auto dlq_subject_for_stream(std::string_view stream_name) -> Result<std::string>;

/// @brief Computes bounded exponential backoff in milliseconds for a retry attempt.
/// @param attempts Number of failed delivery attempts (>= 1).
/// @param policy Relay backoff policy.
/// @return Backoff duration in milliseconds capped at policy.max_backoff_ms.
[[nodiscard]] auto compute_backoff_ms(std::int32_t attempts, const RelayPolicy& policy) noexcept
    -> std::int64_t;

/// @brief Stateful transactional-outbox relay applying exponential backoff and DLQ routing.
class OutboxRelay {
 public:
  /// @brief Creates a relay bound to a publisher and delivery policy.
  /// @param publisher Abstract publish transport.
  /// @param policy Retry and DLQ policy.
  OutboxRelay(BusPublisher& publisher, RelayPolicy policy);

  /// @brief Processes one outbox entry if due, updating its status, attempt count, and next retry timestamp.
  /// @param entry Mutable outbox entry.
  /// @param now_epoch_ms Current timestamp in Unix epoch milliseconds.
  /// @return Resulting RelayOutcome or invalid_argument error on malformed headers/policy.
  [[nodiscard]] auto process_one(OutboxEntry& entry, std::int64_t now_epoch_ms)
      -> Result<RelayOutcome>;

 private:
  BusPublisher& publisher_;
  RelayPolicy policy_;
};

}  // namespace cms::bus
