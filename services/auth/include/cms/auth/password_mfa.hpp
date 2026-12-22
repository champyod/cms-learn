#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <cms/crypto/envelope.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::size_t MIN_PASSWORD_LENGTH = 12;
inline constexpr std::size_t MAX_PASSWORD_LENGTH = 1024;
inline constexpr std::size_t TOTP_SECRET_BYTES = 20;
inline constexpr std::uint64_t TOTP_PERIOD_SECONDS = 30;
inline constexpr std::size_t TOTP_DEFAULT_DIGITS = 6;
inline constexpr std::int64_t TOTP_DEFAULT_DRIFT_STEPS = 1;
inline constexpr std::size_t RECOVERY_CODE_HASH_BYTES = 32;
inline constexpr std::size_t WEBAUTHN_CHALLENGE_BYTES = 32;
inline constexpr std::size_t WEBAUTHN_RP_ID_HASH_BYTES = 32;
inline constexpr std::int32_t COSE_ALG_ES256 = -7;
inline constexpr std::int32_t COSE_ALG_EDDSA = -8;

/// @brief Hash algorithm used for RFC 6238 TOTP generation.
enum class TotpAlgorithm : std::uint8_t {
  sha1 = 0,
  sha256 = 1,
  sha512 = 2,
};

/// @brief Verified parameters returned after enrolling a TOTP factor row.
struct TotpEnrollment {
  std::string principal_id;
  std::string master_key_id;
  std::uint64_t key_version{0};
  std::string aad_text;
};

/// @brief Verified WebAuthn authenticator data fields.
struct AuthenticatorData {
  std::array<std::uint8_t, WEBAUTHN_RP_ID_HASH_BYTES> rp_id_hash{};
  std::uint8_t flags{0};
  std::uint32_t sign_count{0};
};

/// @brief Parsed WebAuthn assertion parameters for verification.
struct WebAuthnAssertionInput {
  std::span<const std::uint8_t> expected_challenge;
  std::string_view expected_origin;
  std::string_view expected_rp_id;
  std::string_view client_data_json;
  std::span<const std::uint8_t> authenticator_data;
  std::span<const std::uint8_t> signature;
  std::span<const std::uint8_t> public_key_cose;
  std::int64_t stored_sign_count{0};
  bool require_user_verification{true};
};

/// @brief Result of verifying a WebAuthn assertion against a stored credential.
struct WebAuthnAssertionResult {
  std::string principal_id;
  std::uint32_t new_sign_count{0};
  bool user_verified{false};
};

/// @brief Configuration for bounded rate limiting with exponential backoff lockout.
struct RateLimitConfig {
  std::size_t max_entries{4096};
  std::uint32_t max_attempts{5};
  std::int64_t window_seconds{300};
  std::int64_t base_lockout_seconds{15};
  std::int64_t max_lockout_seconds{900};
};

/// @brief Decision returned by AuthRateLimiter::check or record_failure.
struct RateLimitDecision {
  bool allowed{false};
  std::int64_t retry_after_seconds{0};
  std::uint32_t failure_count{0};
};

/// @brief Thread-safe bounded-entry sliding-window limiter with exponential backoff lockout.
class AuthRateLimiter {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;

  /// @brief Constructs a rate limiter after validating bounds.
  /// @param config Limiter thresholds and maximum tracked entries.
  /// @param clock Optional monotonic clock source (defaults to std::chrono::steady_clock::now).
  explicit AuthRateLimiter(RateLimitConfig config, Clock clock = {});

  /// @brief Checks whether a key is currently allowed to attempt authentication using the monotonic clock.
  /// @param key Principal or client IP bucket identifier (keys > 128 bytes are SHA-256 hashed).
  /// @return Decision containing allowed flag, retry delay, and failure count.
  [[nodiscard]] auto check(std::string_view key) -> RateLimitDecision;

  /// @brief Checks whether a key is currently allowed to attempt authentication at a monotonic timestamp.
  /// @param key Principal or client IP bucket identifier (keys > 128 bytes are SHA-256 hashed).
  /// @param now_epoch_seconds Monotonic timestamp seconds (clamped against backward jumps).
  /// @return Decision containing allowed flag, retry delay, and failure count.
  [[nodiscard]] auto check(std::string_view key, std::int64_t now_epoch_seconds)
      -> RateLimitDecision;

  /// @brief Records a failed authentication attempt using the monotonic clock.
  /// @param key Principal or client IP bucket identifier (keys > 128 bytes are SHA-256 hashed).
  /// @return Updated decision after recording the failure.
  [[nodiscard]] auto record_failure(std::string_view key) -> RateLimitDecision;

  /// @brief Records a failed authentication attempt and applies exponential lockout when exceeded.
  /// @param key Principal or client IP bucket identifier (keys > 128 bytes are SHA-256 hashed).
  /// @param now_epoch_seconds Monotonic timestamp seconds (clamped against backward jumps).
  /// @return Updated decision after recording the failure.
  [[nodiscard]] auto record_failure(std::string_view key, std::int64_t now_epoch_seconds)
      -> RateLimitDecision;

  /// @brief Clears tracked failure state for a key after a successful authentication.
  /// @param key Principal or client IP bucket identifier.
  void record_success(std::string_view key);

  /// @brief Returns the number of currently tracked keys.
  /// @return Active entry count bounded by max_entries.
  [[nodiscard]] auto size() const noexcept -> std::size_t;

 private:
  struct Entry {
    std::string key;
    std::uint32_t failure_count{0};
    std::int64_t window_start_seconds{0};
    std::int64_t locked_until_seconds{0};
  };

  [[nodiscard]] auto normalize_key(std::string_view raw_key) const -> std::string;
  [[nodiscard]] auto monotonic_now_locked(std::optional<std::int64_t> explicit_now) -> std::int64_t;
  [[nodiscard]] auto check_at_locked(std::string_view key, std::int64_t now_seconds)
      -> RateLimitDecision;
  [[nodiscard]] auto record_failure_at_locked(std::string_view key, std::int64_t now_seconds)
      -> RateLimitDecision;
  [[nodiscard]] auto is_expired(const Entry& entry, std::int64_t now_seconds) const noexcept
      -> bool;
  [[nodiscard]] auto compute_lockout_seconds(std::uint32_t failure_count) const noexcept
      -> std::int64_t;

  RateLimitConfig config_;
  Clock clock_;
  std::int64_t last_monotonic_seconds_{0};
  bool has_last_monotonic_{false};
  mutable std::mutex mutex_;
  std::list<Entry> entries_;
  std::unordered_map<std::string_view, std::list<Entry>::iterator> index_;
};

/// @brief Bounded in-process replay guard rejecting reused or older TOTP time steps per principal.
class TotpReplayGuard {
 public:
  /// @brief Constructs a replay guard with a fixed entry cap.
  /// @param max_entries Maximum tracked principals before evicting the oldest entry.
  explicit TotpReplayGuard(std::size_t max_entries = 16384);

  /// @brief Atomically checks and records a verified TOTP step for a principal.
  /// @param principal_id Principal UUID text.
  /// @param time_step Matched TOTP counter step.
  /// @return True if strictly newer than the last recorded step, false on replay.
  [[nodiscard]] auto accept_step(std::string_view principal_id, std::int64_t time_step) -> bool;

  /// @brief Returns the last accepted TOTP step for a principal, if tracked.
  /// @param principal_id Principal UUID text.
  /// @return Last accepted step or std::nullopt.
  [[nodiscard]] auto last_step(std::string_view principal_id) const -> std::optional<std::int64_t>;

 private:
  std::size_t max_entries_;
  mutable std::mutex mutex_;
  std::list<std::pair<std::string, std::int64_t>> order_;
  std::unordered_map<std::string, std::list<std::pair<std::string, std::int64_t>>::iterator> index_;
};

/// @brief Hashes a password with Argon2id (libsodium INTERACTIVE parameters) per NIST SP 800-63B-4.
/// @param password Plaintext password (at least MIN_PASSWORD_LENGTH codepoints, not all whitespace).
/// @return Encoded Argon2id hash string or invalid_argument/internal error.
[[nodiscard]] auto hash_password(std::string_view password) -> Result<std::string>;

/// @brief Verifies a plaintext password against a stored Argon2id hash string.
/// @param stored_hash Encoded Argon2id hash from principals.password_hash.
/// @param password Plaintext password candidate.
/// @return True strictly on valid match.
[[nodiscard]] auto verify_password(std::string_view stored_hash, std::string_view password) noexcept
    -> bool;

/// @brief Computes an RFC 6238 TOTP code for the given secret and Unix epoch timestamp.
/// @param secret Shared TOTP key bytes.
/// @param epoch_seconds Unix timestamp in seconds.
/// @param period_seconds Time step period in seconds.
/// @param digits Number of decimal digits (6..8).
/// @param algorithm HMAC digest algorithm (RFC 6238 defaults to SHA-1).
/// @return Zero-padded decimal OTP code or error.
[[nodiscard]] auto compute_totp_code(std::span<const std::uint8_t> secret,
                                     std::int64_t epoch_seconds,
                                     std::uint64_t period_seconds = TOTP_PERIOD_SECONDS,
                                     std::size_t digits = TOTP_DEFAULT_DIGITS,
                                     TotpAlgorithm algorithm = TotpAlgorithm::sha1)
    -> Result<std::string>;

/// @brief Verifies an RFC 6238 TOTP code with constant-time compare and replay protection.
/// @param secret Shared TOTP key bytes.
/// @param code Candidate OTP decimal string.
/// @param epoch_seconds Unix timestamp in seconds.
/// @param last_used_step Previously accepted time step, rejected if matched or older.
/// @param drift_steps Allowed step drift in each direction.
/// @param period_seconds Time step period in seconds.
/// @param digits Expected digit count (6..8).
/// @param algorithm HMAC digest algorithm.
/// @return Matched time step or permission_denied/invalid_argument error.
[[nodiscard]] auto verify_totp_code(std::span<const std::uint8_t> secret, std::string_view code,
                                    std::int64_t epoch_seconds,
                                    std::optional<std::int64_t> last_used_step = std::nullopt,
                                    std::int64_t drift_steps = TOTP_DEFAULT_DRIFT_STEPS,
                                    std::uint64_t period_seconds = TOTP_PERIOD_SECONDS,
                                    std::size_t digits = TOTP_DEFAULT_DIGITS,
                                    TotpAlgorithm algorithm = TotpAlgorithm::sha1)
    -> Result<std::int64_t>;

/// @brief Generates a fresh 20-byte CSPRNG TOTP shared secret.
/// @return Random secret bytes or unavailable error.
[[nodiscard]] auto generate_totp_secret() -> Result<std::array<std::uint8_t, TOTP_SECRET_BYTES>>;

/// @brief Seals and upserts a TOTP factor row in totp_factors with canonical AAD binding.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the active master key ring.
/// @param principal_id Principal UUID text.
/// @param secret Raw TOTP shared secret bytes.
/// @param key_version Positive key version (>= 1).
/// @return Stored enrollment metadata or error.
[[nodiscard]] auto enroll_totp_factor(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                      std::string_view principal_id,
                                      std::span<const std::uint8_t> secret,
                                      std::uint64_t key_version = 1) -> Result<TotpEnrollment>;

/// @brief Confirms a pending TOTP factor by verifying a code and enabling the row.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the active master key ring.
/// @param principal_id Principal UUID text.
/// @param code Candidate 6-digit TOTP code.
/// @param epoch_seconds Unix timestamp in seconds.
/// @return Accepted TOTP time step or error.
[[nodiscard]] auto confirm_totp_enrollment(db::PgTransaction& tx,
                                           const crypto::EnvelopeSealer& sealer,
                                           std::string_view principal_id, std::string_view code,
                                           std::int64_t epoch_seconds) -> Result<std::int64_t>;

/// @brief Verifies a TOTP code against an enabled totp_factors row with replay checking.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the active master key ring.
/// @param principal_id Principal UUID text.
/// @param code Candidate 6-digit TOTP code.
/// @param epoch_seconds Unix timestamp in seconds.
/// @param last_used_step Optional previously accepted time step for replay rejection.
/// @param replay_guard Optional shared replay guard updated atomically on match.
/// @return Accepted TOTP time step or error.
[[nodiscard]] auto verify_totp_factor(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                      std::string_view principal_id, std::string_view code,
                                      std::int64_t epoch_seconds,
                                      std::optional<std::int64_t> last_used_step = std::nullopt,
                                      TotpReplayGuard* replay_guard = nullptr)
    -> Result<std::int64_t>;

/// @brief Generates CSPRNG single-use recovery codes formatted as groups of hex characters.
/// @param count Number of codes to generate (1..32).
/// @return Vector of plaintext recovery codes shown once to the user.
[[nodiscard]] auto generate_recovery_codes(std::size_t count = 10)
    -> Result<std::vector<std::string>>;

/// @brief Normalizes and SHA-256 hashes a single recovery code.
/// @param code Plaintext recovery code (case-insensitive, ignores '-' and spaces).
/// @return 32-byte digest or invalid_argument error.
[[nodiscard]] auto hash_recovery_code(std::string_view code)
    -> Result<std::array<std::uint8_t, RECOVERY_CODE_HASH_BYTES>>;

/// @brief Replaces a principal's recovery_codes rows with SHA-256 hashes of the given codes.
/// @param tx Active cms_auth database transaction.
/// @param principal_id Principal UUID text.
/// @param codes Plaintext recovery codes to hash and store.
/// @return Number of inserted rows or error.
[[nodiscard]] auto store_recovery_codes(db::PgTransaction& tx, std::string_view principal_id,
                                        std::span<const std::string> codes) -> Result<std::size_t>;

/// @brief Atomically consumes one unused recovery code row for a principal.
/// @param tx Active cms_auth database transaction.
/// @param principal_id Principal UUID text.
/// @param code Plaintext recovery code candidate.
/// @return Consumed recovery_codes.id UUID text or permission_denied error.
[[nodiscard]] auto consume_recovery_code(db::PgTransaction& tx, std::string_view principal_id,
                                         std::string_view code) -> Result<std::string>;

/// @brief Generates a fresh 32-byte CSPRNG WebAuthn challenge.
/// @return Challenge bytes or unavailable error.
[[nodiscard]] auto generate_webauthn_challenge()
    -> Result<std::array<std::uint8_t, WEBAUTHN_CHALLENGE_BYTES>>;

/// @brief Encodes an ES256 (P-256) public key point into a canonical CBOR COSE_Key byte string.
/// @param x_coord 32-byte big-endian X coordinate.
/// @param y_coord 32-byte big-endian Y coordinate.
/// @return COSE_Key bytes or invalid_argument error.
[[nodiscard]] auto encode_cose_es256_public_key(std::span<const std::uint8_t> x_coord,
                                                std::span<const std::uint8_t> y_coord)
    -> Result<std::vector<std::uint8_t>>;

/// @brief Encodes an Ed25519 public key into a canonical CBOR COSE_Key byte string.
/// @param public_key 32-byte Ed25519 public key.
/// @return COSE_Key bytes or invalid_argument error.
[[nodiscard]] auto encode_cose_ed25519_public_key(std::span<const std::uint8_t> public_key)
    -> Result<std::vector<std::uint8_t>>;

/// @brief Parses WebAuthn authenticatorData header (rpIdHash, flags, big-endian signCount).
/// @param raw Raw authenticatorData bytes (at least 37 bytes).
/// @return Parsed AuthenticatorData or invalid_argument error.
[[nodiscard]] auto parse_authenticator_data(std::span<const std::uint8_t> raw)
    -> Result<AuthenticatorData>;

/// @brief Strictly validates WebAuthn clientDataJSON, authenticatorData, sign_count, and signature.
/// @param input Assertion inputs including COSE public key supporting ES256 (-7) and EdDSA (-8).
/// @return Parsed AuthenticatorData on success or error on validation/clone/signature failure.
[[nodiscard]] auto verify_webauthn_assertion(const WebAuthnAssertionInput& input)
    -> Result<AuthenticatorData>;

/// @brief Validates WebAuthn registration clientDataJSON and authenticatorData before persistence.
/// @param expected_challenge Expected 32-byte challenge.
/// @param expected_origin Exact expected origin string.
/// @param expected_rp_id Exact expected relying party ID.
/// @param client_data_json Raw clientDataJSON bytes.
/// @param authenticator_data Raw authenticatorData bytes.
/// @param require_user_verification Whether the UV flag is required.
/// @return Parsed AuthenticatorData or error.
[[nodiscard]] auto validate_webauthn_registration(std::span<const std::uint8_t> expected_challenge,
                                                  std::string_view expected_origin,
                                                  std::string_view expected_rp_id,
                                                  std::string_view client_data_json,
                                                  std::span<const std::uint8_t> authenticator_data,
                                                  bool require_user_verification = true)
    -> Result<AuthenticatorData>;

/// @brief Inserts a validated WebAuthn credential row into webauthn_credentials.
/// @param tx Active cms_auth database transaction.
/// @param principal_id Principal UUID text.
/// @param credential_id Raw authenticator credential ID bytes.
/// @param public_key_cose CBOR-encoded COSE_Key (ES256 or Ed25519).
/// @param initial_sign_count Non-negative initial signature counter.
/// @param friendly_name Non-empty human label.
/// @return Stored webauthn_credentials.id UUID text or error.
[[nodiscard]] auto store_webauthn_credential(db::PgTransaction& tx, std::string_view principal_id,
                                             std::span<const std::uint8_t> credential_id,
                                             std::span<const std::uint8_t> public_key_cose,
                                             std::int64_t initial_sign_count,
                                             std::string_view friendly_name) -> Result<std::string>;

/// @brief Locks a stored passkey, verifies the assertion, checks sign_count monotonicity, and updates it.
/// @param tx Active cms_auth database transaction.
/// @param credential_id Raw authenticator credential ID bytes.
/// @param expected_challenge Expected 32-byte challenge.
/// @param expected_origin Exact expected origin string.
/// @param expected_rp_id Exact expected relying party ID.
/// @param client_data_json Raw clientDataJSON bytes.
/// @param authenticator_data Raw authenticatorData bytes.
/// @param signature Assertion signature bytes.
/// @param require_user_verification Whether UV flag is required.
/// @return Authenticated principal_id and updated sign_count, or error.
[[nodiscard]] auto verify_and_update_webauthn_assertion(
    db::PgTransaction& tx, std::span<const std::uint8_t> credential_id,
    std::span<const std::uint8_t> expected_challenge, std::string_view expected_origin,
    std::string_view expected_rp_id, std::string_view client_data_json,
    std::span<const std::uint8_t> authenticator_data, std::span<const std::uint8_t> signature,
    bool require_user_verification = true) -> Result<WebAuthnAssertionResult>;

}  // namespace cms::auth
