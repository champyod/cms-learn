#pragma once

#include <string>
#include <string_view>

#include <cms/gateway/response.hpp>

namespace cms::gateway {

/// @brief Percent-encodes every byte outside the unreserved set.
[[nodiscard]] std::string url_encode(std::string_view text);

/// @brief Returns the path when it is a safe local target, otherwise the fallback.
[[nodiscard]] std::string safe_local_path_value(std::string_view next,
                                                std::string_view fallback = "/tasks");

/// @brief Reports whether one decoded path segment is safe to route or echo in a URL.
[[nodiscard]] bool is_safe_path_segment(std::string_view segment);

/// @brief Reports whether a header name is an HTTP token.
[[nodiscard]] bool is_safe_header_name(std::string_view name);

/// @brief Reports whether a header value contains no control characters.
[[nodiscard]] bool is_safe_header_value(std::string_view value);

/// @brief Appends a header after validating its name and value.
void append_response_header(Response& response, std::string name, std::string value);

}  // namespace cms::gateway
