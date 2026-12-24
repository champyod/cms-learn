#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Generates an RFC 9562 UUIDv7 text identifier.
[[nodiscard]] auto generate_uuid_v7() -> Result<std::string>;

/// @brief Checks the canonical 36-character hyphenated UUID text shape.
[[nodiscard]] auto is_valid_uuid_text(std::string_view text) noexcept -> bool;

/// @brief Reinterprets a uint8 span as a std::byte span for PostgreSQL bytea binding.
[[nodiscard]] auto as_byte_span(std::span<const std::uint8_t> bytes)
    -> std::span<const std::byte>;

/// @brief Reinterprets a std::byte vector as a uint8 span for cryptography helpers.
[[nodiscard]] auto as_u8_span(std::span<const std::byte> bytes)
    -> std::span<const std::uint8_t>;

}  // namespace cms::auth
