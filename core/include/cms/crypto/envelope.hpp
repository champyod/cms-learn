#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::crypto {

inline constexpr std::size_t MASTER_KEY_BYTES = 32;
inline constexpr std::size_t DEK_BYTES = 32;
inline constexpr std::size_t NONCE_BYTES = 24;
inline constexpr std::size_t TAG_BYTES = 16;
inline constexpr std::size_t WRAPPED_DEK_BYTES = DEK_BYTES + TAG_BYTES;

/// @brief Encrypted secret record bound to canonical AAD metadata.
struct EnvelopeRecord {
  std::string secret_key;
  std::uint64_t key_version{0};
  std::string master_key_id;
  std::array<std::uint8_t, NONCE_BYTES> dek_nonce{};
  std::array<std::uint8_t, WRAPPED_DEK_BYTES> wrapped_dek{};
  std::array<std::uint8_t, NONCE_BYTES> value_nonce{};
  std::vector<std::uint8_t> ciphertext;
};

/// @brief Master key material that zeroes its storage on destruction or move.
class MasterKey {
 public:
  /// @brief Validates and copies raw master key bytes into a self-zeroing handle.
  /// @param id Non-empty key identifier without '|' or null bytes.
  /// @param key_bytes Exactly MASTER_KEY_BYTES bytes.
  /// @return Validated MasterKey or invalid_argument error.
  [[nodiscard]] static auto from_bytes(std::string_view id,
                                       std::span<const std::uint8_t> key_bytes) -> Result<MasterKey>;

  MasterKey(const MasterKey& other);
  auto operator=(const MasterKey& other) -> MasterKey&;
  MasterKey(MasterKey&& other) noexcept;
  auto operator=(MasterKey&& other) noexcept -> MasterKey&;
  ~MasterKey();

  /// @brief Key identifier used in canonical AAD.
  /// @return Stable reference to the key identifier.
  [[nodiscard]] auto id() const noexcept -> std::string_view;

  /// @brief Raw master key bytes.
  /// @return Read-only span over MASTER_KEY_BYTES bytes.
  [[nodiscard]] auto bytes() const noexcept -> std::span<const std::uint8_t, MASTER_KEY_BYTES>;

 private:
  MasterKey(std::string id, const std::array<std::uint8_t, MASTER_KEY_BYTES>& key_bytes);
  void wipe() noexcept;

  std::string id_;
  std::array<std::uint8_t, MASTER_KEY_BYTES> bytes_{};
};

/// @brief Dual-key ring holding an active primary master key and optional previous key for rotation.
class MasterKeyRing {
 public:
  /// @brief Builds a validated ring rejecting empty or duplicate key identifiers.
  /// @param primary Active master key used for new seals and DEK rewraps.
  /// @param previous Optional retiring master key accepted for decrypt and rewrap.
  /// @return Validated MasterKeyRing or invalid_argument error.
  [[nodiscard]] static auto create(MasterKey primary,
                                   std::optional<MasterKey> previous = std::nullopt)
      -> Result<MasterKeyRing>;

  /// @brief Identifier of the active primary master key.
  /// @return Primary key identifier.
  [[nodiscard]] auto primary_id() const noexcept -> std::string_view;

  /// @brief Active primary master key.
  /// @return Const reference to the primary key.
  [[nodiscard]] auto primary() const noexcept -> const MasterKey&;

  /// @brief Whether a retiring previous master key is loaded.
  /// @return True when a previous key is present.
  [[nodiscard]] auto has_previous() const noexcept -> bool;

  /// @brief Identifier of the retiring previous master key, if loaded.
  /// @return Previous key identifier or std::nullopt.
  [[nodiscard]] auto previous_id() const noexcept -> std::optional<std::string_view>;

  /// @brief Looks up a master key by identifier in constant key slots.
  /// @param key_id Key identifier stored on the envelope record.
  /// @return Pointer to the matching key or nullptr if unknown.
  [[nodiscard]] auto find(std::string_view key_id) const noexcept -> const MasterKey*;

 private:
  MasterKeyRing(MasterKey primary, std::optional<MasterKey> previous);

  MasterKey primary_;
  std::optional<MasterKey> previous_;
};

/// @brief Formats canonical AAD "<secret_key>|<key_version>|<master_key_id>".
/// @param secret_key Logical secret name without '|' or null bytes.
/// @param key_version Monotonic secret version (>= 1).
/// @param master_key_id Master key identifier without '|' or null bytes.
/// @return Canonical AAD string or invalid_argument error.
[[nodiscard]] auto canonical_aad(std::string_view secret_key, std::uint64_t key_version,
                                 std::string_view master_key_id) -> Result<std::string>;

/// @brief XChaCha20-Poly1305 envelope sealer with per-secret DEKs and canonical AAD binding.
class EnvelopeSealer {
 public:
  /// @brief Constructs a sealer from a validated master key ring.
  /// @param ring Dual-key master ring.
  explicit EnvelopeSealer(MasterKeyRing ring);

  /// @brief Encrypts plaintext with a fresh random DEK and binds canonical AAD to wrap and value.
  /// @param secret_key Logical secret name.
  /// @param key_version Secret version (>= 1).
  /// @param plaintext Secret bytes to encrypt.
  /// @return Populated EnvelopeRecord or error without revealing secret material.
  [[nodiscard]] auto seal(std::string_view secret_key, std::uint64_t key_version,
                          std::span<const std::uint8_t> plaintext) const -> Result<EnvelopeRecord>;

  /// @brief String overload of seal().
  /// @param secret_key Logical secret name.
  /// @param key_version Secret version (>= 1).
  /// @param plaintext Secret text to encrypt.
  /// @return Populated EnvelopeRecord or error without revealing secret material.
  [[nodiscard]] auto seal(std::string_view secret_key, std::uint64_t key_version,
                          std::string_view plaintext) const -> Result<EnvelopeRecord>;

  /// @brief Unwraps the DEK and decrypts the ciphertext while verifying canonical AAD.
  /// @param record Envelope record to decrypt.
  /// @return Decrypted plaintext bytes or error without revealing secret material.
  [[nodiscard]] auto open(const EnvelopeRecord& record) const -> Result<std::vector<std::uint8_t>>;

  /// @brief String overload of open().
  /// @param record Envelope record to decrypt.
  /// @return Decrypted plaintext string or error without revealing secret material.
  [[nodiscard]] auto open_string(const EnvelopeRecord& record) const -> Result<std::string>;

  /// @brief Rewraps an existing record under the active primary master key with fresh nonces and updated AAD.
  /// @param record Record encrypted with either primary or previous master key.
  /// @return New EnvelopeRecord bound to the primary master key identifier.
  [[nodiscard]] auto rewrap_dek(const EnvelopeRecord& record) const -> Result<EnvelopeRecord>;

  /// @brief Accesses the configured master key ring.
  /// @return Const reference to the key ring.
  [[nodiscard]] auto key_ring() const noexcept -> const MasterKeyRing&;

 private:
  MasterKeyRing ring_;
};

}  // namespace cms::crypto
