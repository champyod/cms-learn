#pragma once

#include <string_view>
#include <vector>

#include <cms/gateway/response.hpp>

namespace cms::gateway {

inline constexpr std::string_view CSP_STRICT =
    "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; "
    "font-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; "
    "frame-ancestors 'none'; form-action 'self'";
inline constexpr std::string_view HSTS_VALUE = "max-age=31536000; includeSubDomains";
inline constexpr std::string_view REFERRER_POLICY = "no-referrer";
inline constexpr std::string_view PERMISSIONS_POLICY = "camera=(), microphone=(), geolocation=()";

/// @brief Headers every HTML response carries.
[[nodiscard]] std::vector<Header> html_security_headers();

/// @brief Headers every JSON API response carries.
[[nodiscard]] std::vector<Header> api_security_headers();

/// @brief Base browser hardening headers shared by documents, API payloads and static files.
[[nodiscard]] std::vector<Header> base_security_headers();

/// @brief Headers static assets carry: base hardening plus public caching.
[[nodiscard]] std::vector<Header> static_security_headers();

/// @brief Headers an SSE response adds on top of the HTML security headers.
[[nodiscard]] std::vector<Header> sse_headers();

}  // namespace cms::gateway
