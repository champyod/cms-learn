#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Encodes raw bytes as unpadded base64url.
[[nodiscard]] auto encode_b64url(std::span<const std::uint8_t> bytes) -> std::string;

/// @brief Decodes strict unpadded (or correctly padded) base64url, rejecting non-canonical input.
[[nodiscard]] auto decode_b64url(std::string_view text) -> Result<std::vector<std::uint8_t>>;

/// @brief Generates CSPRNG bytes encoded as unpadded base64url.
[[nodiscard]] auto random_b64url(std::size_t num_bytes) -> Result<std::string>;

}  // namespace cms::auth
