#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <cms/crypto/envelope.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::auth {

inline constexpr std::size_t SEAL_KEY_BYTES = 32;
inline constexpr std::string_view SEAL_MASTER_KEY_ENV = "CMS_AUTH_SEAL_MASTER_KEY";
inline constexpr std::string_view SEAL_MASTER_KEY_PREVIOUS_ENV =
    "CMS_AUTH_SEAL_MASTER_KEY_PREVIOUS";

using SealEnvLookup = std::function<std::optional<std::string>(std::string_view)>;

/// @brief Decodes master key file contents: 32 raw bytes, 64 hex chars, or base64 to 32 bytes.
/// @param file_bytes Raw bytes read from the key file.
/// @param env_name Environment variable name reported in errors (never key material).
/// @return 32-byte key or invalid_argument error.
[[nodiscard]] auto decode_master_key_material(std::span<const std::uint8_t> file_bytes,
                                              std::string_view env_name)
    -> Result<std::array<std::uint8_t, SEAL_KEY_BYTES>>;

/// @brief Loads a master key file and constructs a validated crypto::MasterKey.
[[nodiscard]] auto load_master_key(std::string_view path, std::string_view key_id,
                                   std::string_view env_name) -> Result<crypto::MasterKey>;

/// @brief Builds the envelope sealer from CMS_AUTH_SEAL_MASTER_KEY and key ids.
/// @param runtime Runtime config carrying the master key identifiers.
/// @param lookup Optional environment lookup; system environment when empty.
/// @return Envelope sealer or invalid_argument naming the missing or invalid env var.
[[nodiscard]] auto build_sealer_from_runtime(const cms::rpc::RuntimeConfig& runtime,
                                             const SealEnvLookup& lookup = {})
    -> Result<crypto::EnvelopeSealer>;

}  // namespace cms::auth
