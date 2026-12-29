#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include <cms/auth/principal_flows.hpp>
#include <cms/auth/rate_limit.hpp>
#include <cms/auth/session_store.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::auth {

inline constexpr std::string_view DEFAULT_WEBAUTHN_ORIGIN = "https://cms.example.edu";
inline constexpr std::string_view DEFAULT_SIGNING_KID = "cms-auth-k1";
inline constexpr std::string_view DEFAULT_OAUTH_AUDIENCE = "cms-api";
inline constexpr std::size_t DEFAULT_AUTH_DB_CONNECTIONS = 10;

/// @brief Complete runtime configuration of the cms_auth service executable.
struct AuthServiceConfig {
  cms::rpc::RuntimeConfig runtime;
  AuthFlowConfig flow;
  SessionConfig session;
  crypto::EnvelopeSealer sealer;
  std::size_t db_max_connections{DEFAULT_AUTH_DB_CONNECTIONS};
  std::vector<std::string> allowed_peer_sans;
  AuthRateLimitConfig rate_limit{};
};

/// @brief Loads shared runtime env, seal master key, WebAuthn/OIDC config, and session timings.
[[nodiscard]] auto load_auth_service_config() -> Result<AuthServiceConfig>;

/// @brief Extracts the lowercase host from an HTTPS origin URL.
[[nodiscard]] auto host_from_https_origin(std::string_view origin) -> Result<std::string>;

}  // namespace cms::auth
