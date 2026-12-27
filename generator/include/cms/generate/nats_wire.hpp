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

namespace cms::generate {

/// @brief Connection parameters parsed from CMS_NATS_URL.
struct NatsConfig {
  std::string host{};
  std::string port{"4222"};
  std::string username{};
  std::string password{};
  std::string client_name{"cms-generator"};
  bool tls_enabled{false};
  std::string ca_file{};
  std::string cert_file{};
  std::string key_file{};
  std::string server_name{"nats"};
};

/// @brief Parses nats:// or tls:// [user:pass@]host[:port] and validates the host and port.
[[nodiscard]] auto parse_nats_url(std::string_view url, std::string_view client_name = "cms-generator")
    -> Result<NatsConfig>;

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

/// @brief Encodes CONNECT with header support and optional credentials.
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

/// @brief One durable pull consumer the transport ensures exists.
struct JetStreamConsumerSpec {
  std::string stream;
  std::string durable;
  std::string filter_subject;
  std::string deliver_policy{"all"};
  std::int64_t ack_wait_ns{0};
  std::int32_t max_deliver{0};
  std::int32_t max_ack_pending{0};
};

/// @brief JetStream API durable consumer-create request: API subject and JSON body.
struct JetStreamConsumerCreateRequest {
  std::string subject;
  std::string payload;
};

/// @brief Builds the durable pull-consumer create request for a JetStream stream.
[[nodiscard]] auto build_consumer_create_request(const JetStreamConsumerSpec& spec)
    -> JetStreamConsumerCreateRequest;

}  // namespace cms::generate
