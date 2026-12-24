#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/control/audit_ledger.hpp>
#include <cms/control/config_store.hpp>
#include <cms/control/secret_store.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/error.hpp>

namespace cms::control {

inline constexpr std::size_t MAX_UDS_FRAME_BYTES = 1024U * 1024U;
inline constexpr std::int32_t DEFAULT_UDS_TIMEOUT_MS = 5000;

/// @brief Kernel-verified identity of a local Unix domain socket peer from `SO_PEERCRED`.
struct PeerIdentity {
  std::uint32_t uid{0};
  std::uint32_t gid{0};
  std::uint32_t pid{0};
  std::string resolved_username;
  bool authorized{false};
};

/// @brief One health entry returned by `GetServiceHealth`.
struct ServiceHealthEntry {
  std::string service_name;
  bool healthy{false};
  std::string detail;
};

/// @brief Configuration for the local Unix domain socket admin server.
struct UdsServerConfig {
  std::string socket_path;
  std::vector<std::uint32_t> allowed_uids;
  std::vector<std::uint32_t> allowed_gids;
  std::int32_t timeout_ms{DEFAULT_UDS_TIMEOUT_MS};
  bool manage_parent_dir_mode{true};
  cms::authz::CapabilityMask peer_capabilities;
};

/// @brief Dependencies wired into the admin UDS server; null members fail loudly with unavailable.
struct UdsServerHandlers {
  ConfigStore* config_store{nullptr};
  SecretStore* secret_store{nullptr};
  AuditLedger* audit_ledger{nullptr};
  std::function<Result<RotateSealResult>(const cms::authz::ActorContext&, std::string_view,
                                         std::string_view, const ConfigCallContext&)>
      rotate_seal_key;
  std::function<Result<AuditCheckpoint>(const cms::authz::ActorContext&, std::int64_t,
                                        const ConfigCallContext&)>
      create_checkpoint;
  std::function<std::vector<ServiceHealthEntry>()> health_provider;
};

/// @brief Validates a 4-byte big-endian length-prefixed UDS frame header.
/// @param length Declared payload byte count.
/// @return Success when in `[1, MAX_UDS_FRAME_BYTES]`, otherwise invalid_argument.
[[nodiscard]] auto validate_uds_frame_length(std::uint32_t length) -> Result<void>;

/// @brief Encodes a payload with a 4-byte big-endian length prefix.
/// @param payload Frame body bytes.
/// @return Framed byte string or invalid_argument when empty or oversized.
[[nodiscard]] auto encode_uds_frame(std::string_view payload) -> Result<std::string>;

/// @brief Reads one bounded length-prefixed frame from a connected stream socket fd.
/// @param fd Socket file descriptor.
/// @return Decoded frame payload or error.
[[nodiscard]] auto read_uds_frame(int fd) -> Result<std::string>;

/// @brief Writes one bounded length-prefixed frame to a connected stream socket fd.
/// @param fd Socket file descriptor.
/// @param payload Frame body bytes.
/// @return Success or error.
[[nodiscard]] auto write_uds_frame(int fd, std::string_view payload) -> Result<void>;

/// @brief Checks fail-closed allowlist membership for a kernel-verified UID/GID pair.
/// @param uid Verified peer UID from `SO_PEERCRED`.
/// @param gid Verified peer GID from `SO_PEERCRED`.
/// @param allowed_uids Explicitly permitted UIDs.
/// @param allowed_gids Explicitly permitted GIDs.
/// @return True only if at least one allowlist matches.
[[nodiscard]] auto is_peer_uid_gid_allowed(std::uint32_t uid, std::uint32_t gid,
                                           const std::vector<std::uint32_t>& allowed_uids,
                                           const std::vector<std::uint32_t>& allowed_gids) noexcept
    -> bool;

/// @brief Local `AF_UNIX` `SOCK_STREAM` administration server enforcing `SO_PEERCRED` allowlists.
class UdsServer {
 public:
  /// @brief Builds a UdsServer instance without yet binding the socket.
  /// @param config Socket path, allowlists, timeouts, and capability grant mask.
  /// @param handlers Domain store dependencies invoked for authorized requests.
  UdsServer(UdsServerConfig config, UdsServerHandlers handlers);

  UdsServer(const UdsServer&) = delete;
  auto operator=(const UdsServer&) -> UdsServer& = delete;
  UdsServer(UdsServer&&) = delete;
  auto operator=(UdsServer&&) -> UdsServer& = delete;
  ~UdsServer();

  /// @brief Creates parent directory (mode 0750 if managed), removes stale socket safely, binds (0660), and listens.
  /// @return Success or error naming the failing syscall.
  [[nodiscard]] auto bind_and_listen() -> Result<void>;

  /// @brief Accepts and processes exactly one pending client connection.
  /// @param accept_timeout_ms Poll timeout in milliseconds before returning unavailable.
  /// @return Success after handling one request, or error.
  [[nodiscard]] auto serve_one(std::int32_t accept_timeout_ms = DEFAULT_UDS_TIMEOUT_MS)
      -> Result<void>;

  /// @brief Starts a background accept loop serving connections until stop() is called.
  /// @return Success if started (must already be bound).
  [[nodiscard]] auto start() -> Result<void>;

  /// @brief Stops the background accept loop, closes the socket, and unlinks the owned socket file.
  void stop() noexcept;

  /// @brief Returns the configured socket path.
  /// @return Socket path view.
  [[nodiscard]] auto socket_path() const noexcept -> std::string_view;

 private:
  void run_loop();
  void handle_client(int client_fd);
  [[nodiscard]] auto resolve_peer(int client_fd) const -> Result<PeerIdentity>;
  [[nodiscard]] auto build_actor(const PeerIdentity& peer) const -> cms::authz::ActorContext;
  [[nodiscard]] auto dispatch_request(const PeerIdentity& peer, std::string_view raw_request)
      -> std::string;

  UdsServerConfig config_;
  UdsServerHandlers handlers_;
  int listen_fd_{-1};
  bool owns_socket_file_{false};
  std::atomic<bool> stop_requested_{false};
  std::thread accept_thread_;
};

}  // namespace cms::control
