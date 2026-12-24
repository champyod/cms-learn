#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::ctl {

inline constexpr std::string_view DEFAULT_ADMIN_SOCKET_PATH = "/run/cmslearn/admin.sock";
inline constexpr std::size_t MAX_FRAME_BYTES = 1024U * 1024U;
inline constexpr std::int32_t DEFAULT_CLIENT_TIMEOUT_MS = 5000;

/// @brief Connection settings for the local admin Unix domain socket client.
struct UdsClientConfig {
  std::string socket_path{DEFAULT_ADMIN_SOCKET_PATH};
  std::int32_t timeout_ms{DEFAULT_CLIENT_TIMEOUT_MS};
};

/// @brief Parsed JSON response envelope returned by the admin UDS server.
struct UdsResponse {
  bool ok{false};
  std::string request_id;
  std::string traceparent;
  std::string error_code;
  std::string error_message;
  std::string raw_json;
};

/// @brief Escapes a string as a JSON literal including surrounding double quotes.
/// @param text Raw UTF-8 text.
/// @return Quoted, escaped JSON string.
[[nodiscard]] auto json_quote(std::string_view text) -> std::string;

/// @brief Encodes a payload with a 4-byte big-endian length prefix bounded to MAX_FRAME_BYTES.
/// @param payload Frame body bytes.
/// @return Framed byte string or invalid_argument error.
[[nodiscard]] auto encode_frame(std::string_view payload) -> Result<std::string>;

/// @brief Reads one bounded 4-byte length-prefixed frame from a connected socket fd.
/// @param fd Socket file descriptor.
/// @return Decoded frame payload or error.
[[nodiscard]] auto read_frame(int fd) -> Result<std::string>;

/// @brief Writes one bounded 4-byte length-prefixed frame to a connected socket fd.
/// @param fd Socket file descriptor.
/// @param payload Frame body bytes.
/// @return Success or error.
[[nodiscard]] auto write_frame(int fd, std::string_view payload) -> Result<void>;

/// @brief Formats a canonical admin UDS request envelope JSON document.
/// @param method RPC method name.
/// @param params_json Valid JSON object string representing RPC parameters.
/// @param request_id Optional correlation request identifier.
/// @param traceparent Optional W3C traceparent header.
/// @return Encoded request JSON string.
[[nodiscard]] auto build_request_json(std::string_view method, std::string_view params_json,
                                      std::string_view request_id, std::string_view traceparent)
    -> std::string;

/// @brief Parses a raw response JSON envelope checking required `ok` status and error details.
/// @param raw_json Raw JSON response payload from the server.
/// @return Parsed UdsResponse or invalid_argument error on malformed envelopes.
[[nodiscard]] auto parse_response_envelope(std::string_view raw_json) -> Result<UdsResponse>;

/// @brief Connects to the admin Unix domain socket, sends one framed request, and returns the reply.
/// @param config Socket path and I/O timeout settings.
/// @param method Admin RPC method name.
/// @param params_json Valid JSON object string for parameters.
/// @param request_id Optional correlation request identifier.
/// @param traceparent Optional W3C traceparent header.
/// @return Parsed UdsResponse on transport success (caller checks response.ok), or error.
[[nodiscard]] auto send_request(const UdsClientConfig& config, std::string_view method,
                                std::string_view params_json, std::string_view request_id = "",
                                std::string_view traceparent = "") -> Result<UdsResponse>;

}  // namespace cms::ctl
