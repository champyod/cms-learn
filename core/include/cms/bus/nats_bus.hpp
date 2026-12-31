#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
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
inline constexpr std::size_t EXPECTED_STREAM_COUNT = 5;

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

/// @brief Connection, TLS, and ACL authentication configuration for NATS JetStream.
struct NatsClientConfig {
  std::string host{};
  std::uint16_t port{4222};
  bool tls_enabled{true};
  bool require_tls{true};
  bool tls_first{false};
  std::string tls_ca_file{};
  std::string tls_cert_file{};
  std::string tls_key_file{};
  std::string tls_server_name{};
  std::string user{};
  std::string password_env_name{};
  std::string token_env_name{};
  std::string client_name{};
  std::int32_t connect_timeout_ms{5000};
  std::int32_t request_timeout_ms{5000};
  std::int32_t reconnect_delay_ms{250};
};

/// @brief Verified JetStream publish acknowledgement returned by the broker.
struct PubAck {
  std::string stream;
  std::uint64_t seq{0};
  bool duplicate{false};
  std::string domain;
};

/// @brief One message delivered from a JetStream pull consumer.
struct NatsMessage {
  std::string subject;
  std::string reply_subject;
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::uint8_t> payload;
  std::int32_t delivery_count{1};
};

/// @brief Configuration for a durable JetStream pull consumer.
struct PullConsumerOptions {
  std::string stream;
  std::string durable;
  std::string filter_subject;
  std::string dlq_subject;
  std::string deliver_policy{"all"};
  std::uint64_t opt_start_seq{0};
  std::int32_t max_deliver{3};
  std::int64_t ack_wait_ns{30'000'000'000LL};
  std::int32_t batch_size{16};
  std::int32_t pull_expires_ms{1000};
};

/// @brief Summary returned by OutboxRelay::relay_batch().
struct OutboxBatchReport {
  std::size_t claimed{0};
  std::size_t published{0};
  std::size_t failed{0};
};

/// @brief Storage adapter decoupling OutboxRelay batch execution from libpq.
struct OutboxStoreAdapter {
  std::function<Result<std::vector<OutboxEntry>>(std::int32_t batch_size)> claim_due;
  std::function<Result<void>(std::string_view id)> mark_published;
  std::function<Result<void>(std::string_view id, std::int64_t backoff_ms,
                             std::string_view error_text)>
      record_failure;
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

/// @brief Abstract JetStream pull-consumer transport seam for DomainEventConsumer and tests.
class ConsumerTransport {
 public:
  virtual ~ConsumerTransport() = default;

  /// @brief Ensures the durable pull consumer declared in @p options exists.
  [[nodiscard]] virtual auto ensure_consumer(const PullConsumerOptions& options) -> Result<void> = 0;

  /// @brief Pulls up to options.batch_size pending messages waiting up to options.pull_expires_ms.
  [[nodiscard]] virtual auto pull_batch(const PullConsumerOptions& options)
      -> Result<std::vector<NatsMessage>> = 0;

  /// @brief Positively acknowledges a delivered JetStream message.
  [[nodiscard]] virtual auto ack(std::string_view reply_subject) -> Result<void> = 0;

  /// @brief Negatively acknowledges a delivered JetStream message with optional redelivery delay.
  [[nodiscard]] virtual auto nak(
      std::string_view reply_subject,
      std::chrono::milliseconds delay = std::chrono::milliseconds{0}) -> Result<void> = 0;

  /// @brief Extends the broker's ack wait timer for an in-flight message.
  [[nodiscard]] virtual auto in_progress(std::string_view reply_subject) -> Result<void> = 0;

  /// @brief Terminates redelivery of a poison message.
  [[nodiscard]] virtual auto term(std::string_view reply_subject) -> Result<void> = 0;
};

/// @brief Validates NatsClientConfig naming every missing or invalid field without leaking secrets.
/// @param config Connection and TLS configuration to validate.
/// @return Success or invalid_argument error.
[[nodiscard]] auto validate_nats_client_config(const NatsClientConfig& config) -> Result<void>;

/// @brief Parses a JetStream PubAck JSON payload, rejecting broker error responses.
/// @param json_text Raw JSON body returned on the publish reply inbox.
/// @return Validated PubAck or error.
[[nodiscard]] auto parse_jetstream_puback(std::string_view json_text) -> Result<PubAck>;

/// @brief Extracts the 1-based JetStream delivery count from a $JS.ACK.* reply subject.
/// @param reply_subject Broker acknowledgement reply subject.
/// @return Delivery count (>= 1).
[[nodiscard]] auto parse_delivery_count(std::string_view reply_subject) noexcept -> std::int32_t;

/// @brief Thread-safe, TLS-capable NATS JetStream client with mandatory PubAck verification.
///
/// Uses pinned nats.c when CMS_HAVE_NATSC is enabled at build time; otherwise uses the
/// OpenSSL-TLS + JetStream _INBOX PubAck fallback so native builds remain functional and testable.
class NatsJetStreamClient final : public BusPublisher, public ConsumerTransport {
 public:
  /// @brief Constructs a client bound to @p config; connects lazily on first operation.
  explicit NatsJetStreamClient(NatsClientConfig config);
  ~NatsJetStreamClient() override;

  NatsJetStreamClient(const NatsJetStreamClient&) = delete;
  auto operator=(const NatsJetStreamClient&) -> NatsJetStreamClient& = delete;
  NatsJetStreamClient(NatsJetStreamClient&&) = delete;
  auto operator=(NatsJetStreamClient&&) -> NatsJetStreamClient& = delete;

  /// @brief Name of the compiled NATS transport backend ("nats.c" or "openssl-jetstream").
  [[nodiscard]] static auto backend_name() noexcept -> std::string_view;

  /// @brief Publishes a message and succeeds strictly after receiving a valid JetStream PubAck.
  [[nodiscard]] auto publish(
      std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> payload) -> Result<void> override;

  /// @brief Publishes a message with mandatory wire headers and returns the broker PubAck.
  [[nodiscard]] auto publish_with_ack(
      std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> payload) -> Result<PubAck>;

  /// @brief Ensures the durable pull consumer exists on the configured JetStream stream.
  [[nodiscard]] auto ensure_consumer(const PullConsumerOptions& options) -> Result<void> override;

  /// @brief Fetches up to options.batch_size messages from the durable pull consumer.
  [[nodiscard]] auto pull_batch(const PullConsumerOptions& options)
      -> Result<std::vector<NatsMessage>> override;

  [[nodiscard]] auto ack(std::string_view reply_subject) -> Result<void> override;

  [[nodiscard]] auto nak(
      std::string_view reply_subject,
      std::chrono::milliseconds delay = std::chrono::milliseconds{0}) -> Result<void> override;

  [[nodiscard]] auto in_progress(std::string_view reply_subject) -> Result<void> override;

  [[nodiscard]] auto term(std::string_view reply_subject) -> Result<void> override;

  /// @brief Closes the underlying NATS connection and releases sockets/TLS state.
  void close() noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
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

  /// @brief Claims due outbox rows, publishes each, and marks published_at ONLY after publish succeeds.
  /// @param store Storage callbacks backing claim_due, mark_published, and record_failure.
  /// @param batch_size Maximum rows to claim (> 0).
  /// @return Counts of claimed, published, and failed entries.
  [[nodiscard]] auto relay_batch(const OutboxStoreAdapter& store, std::int32_t batch_size)
      -> Result<OutboxBatchReport>;

 private:
  BusPublisher& publisher_;
  RelayPolicy policy_;
};

/// @brief Base class for durable pull consumers with retry, DLQ routing, and clean shutdown.
class DomainEventConsumer {
 public:
  using Handler = std::function<Result<void>(const NatsMessage&)>;

  /// @brief Constructs a consumer bound to a pull transport, DLQ publisher, and optional callback.
  DomainEventConsumer(ConsumerTransport& transport, BusPublisher& dlq_publisher,
                      PullConsumerOptions options, Handler handler = {});
  virtual ~DomainEventConsumer() = default;

  DomainEventConsumer(const DomainEventConsumer&) = delete;
  auto operator=(const DomainEventConsumer&) -> DomainEventConsumer& = delete;
  DomainEventConsumer(DomainEventConsumer&&) = delete;
  auto operator=(DomainEventConsumer&&) -> DomainEventConsumer& = delete;

  /// @brief Pulls and processes a single batch, returning the number of delivered messages handled.
  [[nodiscard]] auto poll_once() -> Result<std::size_t>;

  /// @brief Runs the pull loop until stop() is called.
  [[nodiscard]] auto run() -> Result<void>;

  /// @brief Requests the run loop to exit after the active pull completes.
  void stop() noexcept;

 protected:
  /// @brief Override in subclasses when no Handler callback is supplied.
  [[nodiscard]] virtual auto handle_event(const NatsMessage& message) -> Result<void>;

 private:
  [[nodiscard]] auto route_to_dlq(const NatsMessage& message, const Error& failure)
      -> Result<void>;

  ConsumerTransport& transport_;
  BusPublisher& dlq_publisher_;
  PullConsumerOptions options_;
  Handler handler_;
  std::atomic<bool> stop_{false};
  bool consumer_ready_{false};
};

}  // namespace cms::bus
