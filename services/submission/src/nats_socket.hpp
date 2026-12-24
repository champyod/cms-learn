#pragma once

#include <cms/error.hpp>
#include <cms/submission/nats_wire.hpp>

namespace cms::submission::detail {

/// @brief Blocking TCP socket for the NATS text protocol with poll-bounded reads.
class NatsConnection {
 public:
  NatsConnection() = default;
  NatsConnection(const NatsConnection&) = delete;
  auto operator=(const NatsConnection&) -> NatsConnection& = delete;
  ~NatsConnection();

  [[nodiscard]] auto connect(const NatsConfig& config) -> Result<void>;
  [[nodiscard]] auto write_all(std::string_view data) -> Result<void>;

  /// @brief Polls up to @p timeout_ms for bytes, appending them to @p reader.
  /// @return True when bytes were appended; false on timeout; error on disconnect.
  [[nodiscard]] auto read_into(NatsFrameReader& reader, int timeout_ms) -> Result<bool>;

  void close();
  [[nodiscard]] auto is_open() const -> bool { return fd_ >= 0; }

 private:
  int fd_{-1};
};

}  // namespace cms::submission::detail
