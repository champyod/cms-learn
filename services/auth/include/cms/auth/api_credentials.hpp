#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::int64_t MAX_PAT_TTL_SECONDS = 366LL * 86400LL;
inline constexpr std::size_t MIN_PKCE_VERIFIER_LENGTH = 43;
inline constexpr std::size_t MAX_PKCE_VERIFIER_LENGTH = 128;
inline constexpr std::int64_t MAX_OAUTH_CODE_TTL_SECONDS = 600;
inline constexpr std::int64_t DEFAULT_OAUTH_ACCESS_TTL_SECONDS = 900;
inline constexpr std::int64_t DEFAULT_OAUTH_REFRESH_TTL_SECONDS = 30LL * 86400LL;

/// @brief Newly created Personal Access Token returned exactly once.
struct IssuedPat {
  std::string token_id;
  std::string plaintext_token;
  std::string token_prefix;
  std::int64_t expires_at_epoch{0};
};

/// @brief Result of introspecting a Personal Access Token or OAuth credential.
struct ApiCredentialIntrospection {
  bool active{false};
  std::string token_id;
  std::string principal_id;
  authz::ActorKind actor_kind{authz::ActorKind::unspecified};
  authz::CapabilityMask effective_caps;
  std::int64_t expires_at_epoch{0};
  std::string failure_reason;
};

/// @brief Stored Ed25519 signing key record unsealed from signing_keys.
struct UnsealedSigningKey {
  std::string kid;
  std::string public_jwk_json;
  crypto::Ed25519Keypair keypair;
};

/// @brief Outcome of storing a new signing key under an existing-or-new kid.
struct SigningKeyInsert {
  /// @brief True when this call wrote the row, false when a row for the kid already existed.
  bool inserted{false};
  std::string kid;
  /// @brief Public JWK JSON now stored for the kid (newly written or pre-existing).
  std::string public_jwk_json;
};

/// @brief Public JWKS document backing OAuth 2.1 token verification.
struct JwksDocument {
  std::string jwks_json;
  std::string active_kid;
};

/// @brief Claims embedded in an OAuth 2.1 EdDSA (Ed25519) JWT access token.
struct OAuthJwtClaims {
  std::string iss;
  std::string aud;
  std::string sub;
  std::string jti;
  std::string client_id;
  std::string scope;
  std::int64_t iat{0};
  std::int64_t exp{0};
};

/// @brief Outcome of an OAuth 2.1 authorization code or refresh token exchange.
struct OAuthExchangeResult {
  bool ok{false};
  bool theft_detected{false};
  std::string access_token;
  std::string refresh_token;
  std::string token_type;
  std::int64_t expires_in_seconds{0};
  std::string scope;
  std::string failure_reason;
};

/// @brief Computes IEEE 802.3 CRC32 formatted as 8 lowercase hexadecimal characters.
/// @param data Input byte slice.
/// @return 8-character lowercase hex CRC32 string.
[[nodiscard]] auto compute_crc32_hex(std::string_view data) -> std::string;

/// @brief Validates PAT structure (cmsl_pat_<8-alnum>_<secret><8-hex-crc32>) and checksum.
/// @param token Candidate plaintext PAT string.
/// @return Extracted token_prefix on success or permission_denied/invalid_argument error.
[[nodiscard]] auto verify_pat_format_and_checksum(std::string_view token) -> Result<std::string>;

/// @brief Generates and stores a prefixed, CRC32-checksummed Personal Access Token.
/// @param tx Active cms_auth database transaction.
/// @param principal_id Active principal UUID text.
/// @param label Non-empty token description.
/// @param scopes Non-empty list of valid Wave 0 capability strings.
/// @param ttl_seconds Lifetime in (0, MAX_PAT_TTL_SECONDS].
/// @return Issued PAT containing plaintext token shown once.
[[nodiscard]] auto create_pat(db::PgTransaction& tx, std::string_view principal_id,
                              std::string_view label, std::span<const std::string> scopes,
                              std::int64_t ttl_seconds) -> Result<IssuedPat>;

/// @brief Introspects a PAT enforcing CRC32, expiry, revocation, and live capability intersection.
/// @param tx Active cms_auth database transaction.
/// @param bearer_token Plaintext PAT string.
/// @return Introspection outcome with effective_caps = live_principal_caps & token_scopes.
[[nodiscard]] auto introspect_pat(db::PgTransaction& tx, std::string_view bearer_token)
    -> Result<ApiCredentialIntrospection>;

/// @brief Revokes a Personal Access Token row.
/// @param tx Active cms_auth database transaction.
/// @param token_id PAT UUID text.
/// @param principal_id_filter Optional principal owner restriction.
/// @return True when an active token was revoked, false when absent or already revoked.
[[nodiscard]] auto revoke_pat(db::PgTransaction& tx, std::string_view token_id,
                              std::optional<std::string_view> principal_id_filter = std::nullopt)
    -> Result<bool>;

/// @brief Computes an RFC 7636 PKCE S256 code_challenge from a validated code_verifier.
/// @param code_verifier Verifier string (43..128 unreserved characters).
/// @return Base64url-encoded SHA-256 digest without padding, or error.
[[nodiscard]] auto compute_pkce_s256_challenge(std::string_view code_verifier)
    -> Result<std::string>;

/// @brief Verifies a PKCE S256 challenge while rejecting plain and malformed verifiers.
/// @param code_verifier Verifier submitted at token exchange.
/// @param expected_challenge Stored code_challenge.
/// @param code_challenge_method Method string; strictly requires "S256".
/// @return Success or permission_denied/invalid_argument error.
[[nodiscard]] auto verify_pkce_s256(std::string_view code_verifier,
                                    std::string_view expected_challenge,
                                    std::string_view code_challenge_method) -> Result<void>;

/// @brief Generates an Ed25519 keypair, envelope-seals it, and inserts it into signing_keys.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the active master key ring.
/// @param kid Unique key identifier without '|' or null bytes.
/// @param key_version Positive key version (>= 1).
/// @return Newly stored key identifier and public JWK JSON string.
/// @note A kid that already exists is a conflict, never an overwrite; use
///       create_signing_key_if_absent for a restart-safe bootstrap.
[[nodiscard]] auto create_signing_key(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                      std::string_view kid, std::uint64_t key_version = 1)
    -> Result<std::pair<std::string, std::string>>;

/// @brief Stores a freshly generated Ed25519 signing key unless @p kid already holds a key.
///
/// The insert uses `ON CONFLICT (kid) DO NOTHING`, so a concurrent or repeated bootstrap cannot
/// fail on the primary key. When the kid is already present the stored row is left untouched and
/// reported as `inserted = false`; a kid that disappears between the insert and the follow-up read
/// is an internal error rather than a silent success. Key-material consistency is checked when the
/// row is unsealed, so a row whose public JWK does not match its sealed private key still fails
/// loudly on every load.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the active master key ring.
/// @param kid Unique key identifier without '|' or null bytes.
/// @param key_version Positive key version (>= 1).
/// @return Whether this call inserted the row, plus the stored kid and public JWK JSON.
[[nodiscard]] auto create_signing_key_if_absent(db::PgTransaction& tx,
                                                const crypto::EnvelopeSealer& sealer,
                                                std::string_view kid,
                                                std::uint64_t key_version = 1)
    -> Result<SigningKeyInsert>;

/// @brief Loads and unseals the active Ed25519 signing key from signing_keys.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the matching master key ring.
/// @return Unsealed signing key handle or error.
[[nodiscard]] auto load_active_signing_key(db::PgTransaction& tx,
                                           const crypto::EnvelopeSealer& sealer)
    -> Result<UnsealedSigningKey>;

/// @brief Loads and unseals a specific Ed25519 signing key by kid from signing_keys.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the matching master key ring.
/// @param kid Signing key identifier.
/// @return Unsealed signing key handle or error.
[[nodiscard]] auto load_signing_key_by_kid(db::PgTransaction& tx,
                                           const crypto::EnvelopeSealer& sealer,
                                           std::string_view kid) -> Result<UnsealedSigningKey>;

/// @brief Exports active public Ed25519 keys from signing_keys as an RFC 7517 JWKS JSON document.
/// @param tx Active cms_auth database transaction.
/// @return JWKS JSON document and active key identifier.
[[nodiscard]] auto export_jwks(db::PgTransaction& tx) -> Result<JwksDocument>;

/// @brief Signs OAuth 2.1 access token claims as an EdDSA (Ed25519) JWT.
/// @param keypair Ed25519 signing keypair.
/// @param kid Key identifier written into the JWT header.
/// @param claims Required JWT claims (exp > iat).
/// @return Compact JWS string or error.
[[nodiscard]] auto issue_eddsa_jwt(const crypto::Ed25519Keypair& keypair, std::string_view kid,
                                   const OAuthJwtClaims& claims) -> Result<std::string>;

/// @brief Verifies an EdDSA (Ed25519) JWT signature, header algorithm, kid, issuer, audience, and expiry.
/// @param public_key 32-byte Ed25519 public key.
/// @param expected_kid Expected JWT header kid (empty skips kid equality check).
/// @param token Compact JWS string.
/// @param now_epoch_seconds Current Unix timestamp in seconds.
/// @param expected_issuer Expected iss claim.
/// @param expected_audience Expected aud claim.
/// @return Verified OAuthJwtClaims or error.
[[nodiscard]] auto verify_eddsa_jwt(std::span<const std::uint8_t> public_key,
                                    std::string_view expected_kid, std::string_view token,
                                    std::int64_t now_epoch_seconds,
                                    std::string_view expected_issuer,
                                    std::string_view expected_audience) -> Result<OAuthJwtClaims>;

/// @brief Issues and stores a single-use PKCE S256 authorization code in oauth_authorization_codes.
/// @param tx Active cms_auth database transaction.
/// @param client_id Registered oauth_clients.id.
/// @param principal_id Active principal UUID text.
/// @param redirect_uri Exact registered redirect URI.
/// @param code_challenge PKCE S256 challenge string.
/// @param code_challenge_method Must strictly equal "S256".
/// @param scopes Non-empty scopes allowed by client and valid in Wave 0 vocabulary.
/// @param ttl_seconds Lifetime in (0, MAX_OAUTH_CODE_TTL_SECONDS].
/// @return Plaintext authorization code returned once.
[[nodiscard]] auto create_authorization_code(
    db::PgTransaction& tx, std::string_view client_id, std::string_view principal_id,
    std::string_view redirect_uri, std::string_view code_challenge,
    std::string_view code_challenge_method, std::span<const std::string> scopes,
    std::int64_t ttl_seconds = 300) -> Result<std::string>;

/// @brief Atomically consumes a single-use PKCE S256 code and issues an EdDSA JWT + refresh token.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer for active signing_keys entry.
/// @param client_id OAuth client identifier.
/// @param code Plaintext authorization code.
/// @param redirect_uri Exact redirect URI matching the code.
/// @param code_verifier PKCE verifier matching the stored S256 challenge.
/// @param issuer JWT iss claim.
/// @param audience JWT aud claim.
/// @param access_ttl_seconds Access token lifetime in seconds.
/// @param refresh_ttl_seconds Refresh token lifetime in seconds.
/// @return Exchange outcome containing tokens and intersected scopes.
[[nodiscard]] auto exchange_authorization_code(
    db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer, std::string_view client_id,
    std::string_view code, std::string_view redirect_uri, std::string_view code_verifier,
    std::string_view issuer, std::string_view audience,
    std::int64_t access_ttl_seconds = DEFAULT_OAUTH_ACCESS_TTL_SECONDS,
    std::int64_t refresh_ttl_seconds = DEFAULT_OAUTH_REFRESH_TTL_SECONDS)
    -> Result<OAuthExchangeResult>;

/// @brief Rotates an OAuth refresh token, revoking its full family on reuse and intersecting live caps.
/// @param tx Active cms_auth database transaction (caller must commit when theft_detected is true).
/// @param sealer Envelope sealer for active signing_keys entry.
/// @param client_id OAuth client identifier.
/// @param refresh_token Plaintext refresh token.
/// @param issuer JWT iss claim.
/// @param audience JWT aud claim.
/// @param access_ttl_seconds Access token lifetime in seconds.
/// @param refresh_ttl_seconds Refresh token lifetime in seconds.
/// @return Exchange outcome containing rotated tokens or theft_detected flag.
[[nodiscard]] auto exchange_refresh_token(
    db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer, std::string_view client_id,
    std::string_view refresh_token, std::string_view issuer, std::string_view audience,
    std::int64_t access_ttl_seconds = DEFAULT_OAUTH_ACCESS_TTL_SECONDS,
    std::int64_t refresh_ttl_seconds = DEFAULT_OAUTH_REFRESH_TTL_SECONDS)
    -> Result<OAuthExchangeResult>;

}  // namespace cms::auth
