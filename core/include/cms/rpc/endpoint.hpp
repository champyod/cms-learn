#pragma once

#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::rpc {

/// @brief Converts a service endpoint URL or bare authority into the host:port target gRPC takes.
/// @param endpoint `http(s)://` URL with optional trailing slash, or bare `host:port`/`host`.
/// @return Target authority, or invalid_argument for malformed input without echoing userinfo.
[[nodiscard]] auto endpoint_to_target(std::string_view endpoint) -> Result<std::string>;

}  // namespace cms::rpc
