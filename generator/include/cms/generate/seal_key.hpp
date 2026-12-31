#pragma once

#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief Decodes a generator seal key file: 32 raw bytes, 64 hex chars, or base64 of 32 bytes.
///
/// @param contents The raw file bytes.
/// @param env_name The variable named in a refusal.
/// @return The 32 raw key bytes, or the refusal naming @p env_name.
[[nodiscard]] auto decode_seal_key_material(std::string_view contents, std::string_view env_name)
    -> Result<std::string>;

/// @brief Reads and decodes the generator seal key file at @p path.
[[nodiscard]] auto read_seal_key_file(std::string_view path, std::string_view env_name)
    -> Result<std::string>;

}  // namespace cms::generate
