#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::crypto {

inline constexpr std::string_view PASETO_V4_PUBLIC_HEADER = "v4.public.";
inline constexpr std::size_t ED25519_SEED_BYTES = 32;
inline constexpr std::size_t ED25519_PUBLIC_KEY_BYTES = 32;
inline constexpr std::size_t ED25519_SECRET_KEY_BYTES = 64;
inline constexpr std::size_t ED25519_SIGNATURE_BYTES = 64;
inline constexpr std::int64_t MAX_ASSERTION_TTL_SECONDS = 300;
inline constexpr std::int64_t MAX_CLOCK_SKEW_SECONDS = 5;

/// @brief Ed25519 signing keypair that zeroes its secret key bytes on destruction or move.
class Ed25519Keypair {
 public:
  /// @brief Generates a random Ed25519 signing keypair via libsodium.
  /// @return Newly generated keypair or unavailable error.
  [[nodiscard]] static auto generate() -> Result<Ed25519Keypair>;

  /// @brief Derives a deterministic Ed25519 keypair from a 32-byte seed.
  /// @param seed Exactly ED25519_SEED_BYTES bytes.
  /// @return Derived keypair or invalid_argument error.
  [[nodiscard]] static auto from_seed(std::span<const std::uint8_t> seed) -> Result<Ed25519Keypair>;

  /// @brief Loads an existing 64-byte libsodium Ed25519 secret key and extracts its public key.
  /// @param secret_key Exactly ED25519_SECRET_KEY_BYTES bytes.
  /// @return Loaded keypair or invalid_argument error.
  [[nodiscard]] static auto from_secret_key(std::span<const std::uint8_t> secret_key)
      -> Result<Ed25519Keypair>;

  Ed25519Keypair(const Ed25519Keypair& other);
  auto operator=(const Ed25519Keypair& other) -> Ed25519Keypair&;
  Ed25519Keypair(Ed25519Keypair&& other) noexcept;
  auto operator=(Ed25519Keypair&& other) noexcept -> Ed25519Keypair&;
  ~Ed25519Keypair();

  /// @brief Ed25519 public verification key.
  /// @return Span over ED25519_PUBLIC_KEY_BYTES bytes.
  [[nodiscard]] auto public_key() const noexcept
      -> std::span<const std::uint8_t, ED25519_PUBLIC_KEY_BYTES>;

  /// @brief Ed25519 libsodium secret signing key.
  /// @return Span over ED25519_SECRET_KEY_BYTES bytes.
  [[nodiscard]] auto secret_key() const noexcept
      -> std::span<const std::uint8_t, ED25519_SECRET_KEY_BYTES>;

 private:
  Ed25519Keypair(const std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES>& public_key,
                 const std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES>& secret_key);
  void wipe() noexcept;

  std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES> public_key_{};
  std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES> secret_key_{};
};

/// @brief Verified raw message and footer returned by PASETO v4.public verification.
struct PasetoVerifiedPayload {
  std::string message;
  std::string footer;
};

/// @brief Frozen East-West caller assertion claims (including ADR 0087 step-up binding).
struct AssertionClaims {
  std::string iss;
  std::string aud;
  std::string sub;
  std::string actor_kind;
  std::vector<std::string> caps;
  std::int64_t iat{0};
  std::int64_t exp{0};
  std::string jti;
  std::string peer_san;
  std::string kid;
  std::int64_t step_up_exp{0};
  std::string auth_method{};
};

using PasetoClaims = AssertionClaims;

/// @brief Verification policy applied when accepting an East-West PASETO assertion.
struct VerifyAssertionOptions {
  std::string expected_audience;
  std::string expected_peer_san;
  std::string expected_issuer;
  std::int64_t now_epoch_seconds{0};
  std::int64_t max_clock_skew_seconds{MAX_CLOCK_SKEW_SECONDS};
  std::int64_t max_ttl_seconds{MAX_ASSERTION_TTL_SECONDS};
  std::string implicit_assertion;
  bool require_step_up{false};
};

/// @brief Checks whether verified claims carry a live MFA step-up window at @p now_epoch_seconds.
/// @param claims Verified assertion claims.
/// @param now_epoch_seconds Current Unix epoch timestamp in seconds.
/// @return True when step_up_exp is strictly greater than now_epoch_seconds and exp has not passed.
[[nodiscard]] auto has_valid_step_up(const AssertionClaims& claims,
                                     std::int64_t now_epoch_seconds) noexcept -> bool;

/// @brief Computes PASETO Pre-Authentication Encoding (LE64 count followed by LE64 len + bytes).
/// @param pieces Ordered byte slices to authenticate.
/// @return Canonical PAE byte string.
[[nodiscard]] auto pre_authentication_encoding(std::span<const std::string_view> pieces)
    -> std::string;

/// @brief Signs raw bytes as a PASETO v4.public token using Ed25519 and PAE.
/// @param secret_key Exactly ED25519_SECRET_KEY_BYTES bytes.
/// @param message Payload bytes.
/// @param footer Optional unencrypted authenticated footer bytes.
/// @param implicit_assertion Optional implicit assertion bound into PAE only.
/// @return Encoded v4.public token string or error.
[[nodiscard]] auto paseto_v4_public_sign(std::span<const std::uint8_t> secret_key,
                                         std::string_view message, std::string_view footer = "",
                                         std::string_view implicit_assertion = "")
    -> Result<std::string>;

/// @brief Verifies a PASETO v4.public token signature and returns its authenticated message and footer.
/// @param public_key Exactly ED25519_PUBLIC_KEY_BYTES bytes.
/// @param token Token string beginning with "v4.public.".
/// @param implicit_assertion Optional implicit assertion bound into PAE only.
/// @return Verified message and footer or error.
[[nodiscard]] auto paseto_v4_public_verify(std::span<const std::uint8_t> public_key,
                                           std::string_view token,
                                           std::string_view implicit_assertion = "")
    -> Result<PasetoVerifiedPayload>;

/// @brief Mints a Wave 0 East-West assertion token with deterministic JSON claims and kid footer.
/// @param keypair Ed25519 signing keypair.
/// @param claims Required assertion claims (TTL must be in [1, MAX_ASSERTION_TTL_SECONDS]).
/// @param implicit_assertion Optional implicit assertion bound into PAE only.
/// @return Encoded v4.public assertion token or error.
[[nodiscard]] auto mint_assertion(const Ed25519Keypair& keypair, const AssertionClaims& claims,
                                  std::string_view implicit_assertion = "") -> Result<std::string>;

/// @brief Verifies signature, footer kid binding, claim schema, TTL, skew, audience, and peer SAN.
/// @param public_key Ed25519 public key bytes.
/// @param token Encoded v4.public assertion token.
/// @param options Verification constraints.
/// @return Parsed and validated AssertionClaims or error.
[[nodiscard]] auto verify_assertion(std::span<const std::uint8_t> public_key,
                                    std::string_view token,
                                    const VerifyAssertionOptions& options)
    -> Result<AssertionClaims>;

}  // namespace cms::crypto
