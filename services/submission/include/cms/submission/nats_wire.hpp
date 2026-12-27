#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::submission {

inline constexpr std::string_view DEAD_LETTER_PROTO_TYPE = "cms.v1.DeadLetterEnvelope";
inline constexpr std::string_view JUDGE_EVENTS_DLQ_SUBJECT = "cms.dlq.judge.events";

/// @brief Connection parameters parsed from CMS_NATS_URL.
struct NatsConfig {
  std::string host;
  std::string port{"4222"};
  std::string username;
  std::string password;
  std::string client_name{"cms-submission"};
  bool tls{false};
  std::string tls_ca_file;
  std::string tls_cert_file;
  std::string tls_key_file;
};

/// @brief Parses nats:// or tls:// [user:pass@]host[:port] and validates the host and port.
[[nodiscard]] auto parse_nats_url(std::string_view url, std::string_view client_name = "cms-submission")
    -> Result<NatsConfig>;

/// @brief Loads CMS_NATS_URL (required), optional CMS_NATS_CLIENT_NAME, and TLS CA/cert paths.
[[nodiscard]] auto load_nats_config_from_env() -> Result<NatsConfig>;

enum class NatsFrameKind : std::uint8_t {
  msg,
  hmsg,
  ping,
  pong,
  ok,
  err,
  info,
  other,
};

/// @brief One decoded NATS protocol frame.
struct NatsFrame {
  NatsFrameKind kind{NatsFrameKind::other};
  std::string subject;
  std::string sid;
  std::string reply;
  std::string text;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string payload;
  int status_code{0};
};

/// @brief Incremental parser for the NATS text protocol (MSG/HMSG and control lines).
class NatsFrameReader {
 public:
  void append(std::string_view data);

  /// @return Next complete frame, nullopt when more bytes are needed, or a malformed-frame error.
  [[nodiscard]] auto next() -> std::optional<Result<NatsFrame>>;

  [[nodiscard]] auto buffered_bytes() const -> std::size_t { return buffer_.size(); }

 private:
  std::string buffer_;
};

/// @brief Encodes CONNECT plus the header flag used by every publish/subscribe path.
[[nodiscard]] auto encode_connect(const NatsConfig& config) -> std::string;

/// @brief Encodes HPUB with a NATS/1.0 header block and raw payload.
[[nodiscard]] auto encode_hpub(
    std::string_view subject,
    std::span<const std::pair<std::string, std::string>> headers,
    std::string_view payload) -> Result<std::string>;

/// @brief Encodes PUB for a subject with an optional reply subject.
[[nodiscard]] auto encode_pub(std::string_view subject, std::string_view reply,
                              std::string_view payload) -> std::string;

/// @brief Encodes SUB for one subject with an explicit subscription id.
[[nodiscard]] auto encode_sub(std::string_view subject, std::string_view sid) -> std::string;

/// @brief Encodes a small UTF-8 control reply such as "+ACK" to a reply subject.
[[nodiscard]] auto encode_ack(std::string_view reply_subject, std::string_view token) -> std::string;

/// @brief Appends a JSON string literal, escaping quotes, backslashes and control bytes.
void append_json_string(std::string& out, std::string_view text);

/// @brief JetStream API durable consumer-create request: API subject and JSON body.
struct JetStreamConsumerCreateRequest {
  std::string subject;
  std::string payload;
};

/// @brief Builds the durable pull-consumer create request for a JetStream stream.
///
/// The JetStream API wraps the consumer configuration: `stream_name` and `config` are the only
/// top-level fields and every ConsumerConfig field lives inside `config`.
[[nodiscard]] auto build_consumer_create_request(std::string_view stream, std::string_view durable,
                                                 std::string_view filter_subject,
                                                 std::int32_t max_deliver)
    -> JetStreamConsumerCreateRequest;

/// @brief Dead-letter record for a judge event the consumer cannot apply.
struct DeadLetterEnvelope {
  std::string original_stream;
  std::string original_subject;
  std::string original_proto_type;
  std::string original_msg_id;
  std::string original_payload_bytes;
  std::string failure_reason;
  std::int32_t delivery_count{0};
  std::string request_id;
  std::string traceparent;
  std::int64_t dead_lettered_at_ms{0};
};

/// @brief Encodes `cms.v1.DeadLetterEnvelope` protobuf bytes for the CMS_DLQ stream.
[[nodiscard]] auto encode_dead_letter_envelope(const DeadLetterEnvelope& envelope) -> std::string;

}  // namespace cms::submission
