#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::control {

inline constexpr std::string_view CONTROL_SEAL_MASTER_KEY_ENV = "CMS_CONTROL_SEAL_MASTER_KEY";
inline constexpr std::string_view CONTROL_SEAL_MASTER_KEY_PREVIOUS_ENV =
    "CMS_CONTROL_SEAL_MASTER_KEY_PREVIOUS";

/// @brief Loaded Ed25519 keypair and identifier used to sign audit checkpoints.
struct CheckpointSigningKey {
  CheckpointSigningKey(cms::crypto::Ed25519Keypair keypair_in, std::string key_id_in)
      : keypair(std::move(keypair_in)), key_id(std::move(key_id_in)) {}

  cms::crypto::Ed25519Keypair keypair;
  std::string key_id;
};

/// @brief Decodes a 32-byte master key from raw bytes, 64-char hex, or base64 file contents.
[[nodiscard]] auto decode_master_key_material(std::string_view contents,
                                              std::string_view env_var) -> Result<
    std::array<std::uint8_t, cms::crypto::MASTER_KEY_BYTES>>;

/// @brief Decodes an Ed25519 keypair from a 32-byte seed or 64-byte secret key (raw, hex, base64).
[[nodiscard]] auto decode_ed25519_key_material(std::string_view contents,
                                               std::string_view env_var)
    -> Result<cms::crypto::Ed25519Keypair>;

/// @brief Loads the primary and optional previous master key ring from CMS_CONTROL_SEAL_MASTER_KEY.
/// @param runtime Runtime config carrying the master key identifiers.
/// @param lookup Optional environment lookup; system environment when empty.
/// @return Master key ring or invalid_argument naming the missing or invalid env var.
[[nodiscard]] auto load_master_key_ring(const cms::rpc::RuntimeConfig& runtime,
                                        const cms::rpc::EnvLookup& lookup = {})
    -> Result<cms::crypto::MasterKeyRing>;

/// @brief Loads the required Ed25519 checkpoint signing key and identifier from runtime config env.
[[nodiscard]] auto load_checkpoint_signing_key(const cms::rpc::RuntimeConfig& runtime)
    -> Result<CheckpointSigningKey>;

}  // namespace cms::control
