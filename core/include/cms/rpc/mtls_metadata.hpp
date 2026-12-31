#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::rpc {

inline constexpr std::string_view METADATA_ASSERTION = "x-cms-assertion";
inline constexpr std::string_view METADATA_REQUEST_ID = "x-request-id";
inline constexpr std::string_view METADATA_TRACEPARENT = "traceparent";
inline constexpr std::int32_t MIN_REFRESH_INTERVAL_SECONDS = 30;
inline constexpr std::int32_t MAX_REFRESH_INTERVAL_SECONDS = 3600;

/// @brief Disk-backed step-ca mTLS configuration loaded without defaults.
struct MtlsConfig {
  std::string cert_path;
  std::string key_path;
  std::string ca_bundle_path;
  std::int32_t refresh_interval_seconds{600};
  std::vector<std::string> allowed_peer_sans;
  std::string identity;
};

/// @brief Required East-West gRPC metadata extracted from an incoming RPC.
struct RpcMetadata {
  std::string assertion;
  std::string request_id;
  std::string traceparent;
};

/// @brief Validates mTLS paths, non-empty files, refresh bounds, and SAN allowlist.
/// @param config Configuration to verify.
/// @return Success or invalid_argument naming every missing or malformed field.
[[nodiscard]] auto validate_mtls_config(const MtlsConfig& config) -> Result<void>;

/// @brief Checks exact allowlist membership for an authenticated mTLS peer SAN.
/// @param peer_san Peer SAN extracted from the client certificate.
/// @param allowed_peer_sans Configured allowlist of permitted SANs.
/// @return True when peer_san is non-empty and matches an allowlist entry verbatim.
[[nodiscard]] auto is_peer_san_allowed(std::string_view peer_san,
                                       std::span<const std::string> allowed_peer_sans) noexcept
    -> bool;

/// @brief Validates presence of all mandatory East-West gRPC metadata headers.
/// @param metadata Extracted RPC metadata.
/// @return Success or invalid_argument naming every missing metadata key.
[[nodiscard]] auto validate_rpc_metadata(const RpcMetadata& metadata) -> Result<void>;

/// @brief Enforces allowlist admission and exact binding between mTLS peer SAN and assertion peer_san.
/// @param mtls_peer_san Verified SAN from the TLS peer certificate.
/// @param assertion_peer_san peer_san claim from the verified PASETO assertion.
/// @param allowed_peer_sans Configured allowlist of permitted SANs.
/// @return Success or permission_denied error.
[[nodiscard]] auto verify_peer_san_binding(std::string_view mtls_peer_san,
                                           std::string_view assertion_peer_san,
                                           std::span<const std::string> allowed_peer_sans)
    -> Result<void>;

}  // namespace cms::rpc
