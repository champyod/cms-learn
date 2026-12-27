#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/nats_runtime.hpp>

#include <openssl/ssl.h>

namespace cms::judge::runtime::detail {

enum class NatsFrameKind : std::uint8_t { msg, hmsg, ping, pong, ok, err, info, other };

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

 private:
  [[nodiscard]] auto parse_message_frame(std::size_t line_end,
                                         const std::vector<std::string_view>& tokens)
      -> std::optional<Result<NatsFrame>>;

  std::string buffer_;
};

/// @brief Blocking TCP socket for the NATS text protocol with poll-bounded reads.
class NatsConnection {
 public:
  NatsConnection() = default;
  NatsConnection(const NatsConnection&) = delete;
  auto operator=(const NatsConnection&) -> NatsConnection& = delete;
  ~NatsConnection();

  [[nodiscard]] auto connect(const NatsConfig& config) -> Result<void>;
  [[nodiscard]] auto write_all(std::string_view data) -> Result<void>;

  /// @return True when bytes were appended; false on timeout; error on disconnect.
  [[nodiscard]] auto read_into(NatsFrameReader& reader, int timeout_ms) -> Result<bool>;

  /// @brief Performs the TLS client handshake on the connected socket (NATS upgrades after INFO).
  [[nodiscard]] auto upgrade_tls(const NatsConfig& config) -> Result<void>;

  void close();
  [[nodiscard]] auto is_open() const -> bool { return fd_ >= 0; }
  [[nodiscard]] auto is_tls() const -> bool { return ssl_ != nullptr; }

 private:
  int fd_{-1};
  SSL_CTX* ctx_{nullptr};
  SSL* ssl_{nullptr};
};

/// @brief Encodes CONNECT plus the header flag used by every publish/subscribe path.
[[nodiscard]] auto encode_connect(const NatsConfig& config) -> std::string;

/// @brief Encodes HPUB with a NATS/1.0 header block and raw payload.
[[nodiscard]] auto encode_hpub(std::string_view subject,
                               std::span<const std::pair<std::string, std::string>> headers,
                               std::string_view payload) -> Result<std::string>;

/// @brief Encodes PUB for a subject with an optional reply subject.
[[nodiscard]] auto encode_pub(std::string_view subject, std::string_view reply,
                              std::string_view payload) -> std::string;

/// @brief Encodes SUB for one subject with an explicit subscription id.
[[nodiscard]] auto encode_sub(std::string_view subject, std::string_view sid) -> std::string;

/// @brief Encodes a control reply token such as "+ACK" or "+WPI" to a reply subject.
[[nodiscard]] auto encode_ack(std::string_view reply_subject, std::string_view token) -> std::string;

/// @brief Returns a unique inbox subject for API requests.
[[nodiscard]] auto make_inbox() -> std::string;

/// @brief Opens the connection and completes the INFO/CONNECT/PING/PONG handshake.
[[nodiscard]] auto connect_and_handshake(const NatsConfig& config, NatsConnection& connection,
                                         NatsFrameReader& reader) -> Result<void>;

}  // namespace cms::judge::runtime::detail
