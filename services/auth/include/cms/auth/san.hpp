#pragma once

#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::string_view SERVICE_SAN_PREFIX = "cms-";

/// @brief Checks whether a bare service name is one of the eight deployed services.
[[nodiscard]] auto is_known_service_name(std::string_view service_name) noexcept -> bool;

/// @brief Derives the bare service name from a verified mTLS SAN `cms-<svc>`.
[[nodiscard]] auto service_name_from_san(std::string_view peer_san) -> Result<std::string>;

/// @brief Builds the canonical raw mTLS SAN `cms-<svc>` from a bare service name.
[[nodiscard]] auto san_for_service(std::string_view service_name) -> Result<std::string>;

/// @brief Validates and returns a bare assertion audience (rejects `cms-` prefix and unknown names).
[[nodiscard]] auto normalize_assertion_audience(std::string_view audience) -> Result<std::string>;

}  // namespace cms::auth
