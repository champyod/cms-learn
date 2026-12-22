#pragma once

#include <array>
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

inline constexpr std::array<std::string_view, 3> ALLOWED_ASSERTION_CALLERS{
    "gateway",
    "control",
    "generator",
};
inline constexpr std::int64_t DEFAULT_ASSERTION_TTL_SECONDS = 60;
inline constexpr std::string_view ACCOUNT_CLOSED_EVENT_SUBJECT = "cms.domain.auth.account_closed";
inline constexpr std::string_view ACCOUNT_CLOSED_PROTO_TYPE = "cms.v1.AccountClosedEvent";

/// @brief Validated school OIDC provider configuration.
struct OidcProviderConfig {
  std::string provider_id;
  std::string issuer;
  std::string client_id;
  std::vector<std::string> allowed_domains;
};

/// @brief Verified OIDC ID token claims evaluated before linking or provisioning.
struct OidcIdTokenClaims {
  std::string iss;
  std::string aud;
  std::string sub;
  std::string email;
  bool email_verified{false};
  std::string nonce;
  std::string display_name;
  std::int64_t iat{0};
  std::int64_t exp{0};
};

/// @brief Outcome of resolving, linking, or provisioning an OIDC identity.
struct OidcLinkResult {
  std::string principal_id;
  bool newly_linked{false};
  bool newly_provisioned{false};
};

/// @brief Inputs for minting a Layer 3 East-West PASETO v4.public assertion.
struct MintServiceAssertionInput {
  std::string caller_peer_san;
  std::string target_service;
  std::string issuer;
  std::string subject_id;
  authz::ActorKind actor_kind{authz::ActorKind::unspecified};
  authz::CapabilityMask caps;
  std::int64_t ttl_seconds{0};
  std::int64_t now_epoch_seconds{0};
};

/// @brief Minted PASETO v4.public assertion token and expiration timestamp.
struct MintedAssertion {
  std::string paseto_assertion;
  std::int64_t expires_at_epoch{0};
  std::string kid;
};

/// @brief Request parameters for transactional account erasure.
struct CloseAccountInput {
  std::string principal_id;
  std::string requested_by_id;
  authz::ActorKind requested_by_kind{authz::ActorKind::unspecified};
  std::string reason;
  std::string request_id;
  std::string traceparent;
};

/// @brief Outcome of closing and erasing an account inside one database transaction.
struct CloseAccountResult {
  std::string principal_id;
  std::int64_t closed_at_epoch{0};
  std::string outbox_event_id;
};

/// @brief Checks whether a caller mTLS peer SAN is allowed to mint East-West assertions.
/// @param caller_peer_san Verified mTLS peer SAN string.
/// @return True strictly for gateway, control, or generator.
[[nodiscard]] auto is_allowed_assertion_caller(std::string_view caller_peer_san) noexcept -> bool;

/// @brief Validates OIDC state, nonce, claims, mandatory email_verified, and allowed domain.
/// @param config Provider configuration including organization allowed_domains.
/// @param expected_state Expected CSRF state saved before redirect.
/// @param callback_state State returned in the callback query string.
/// @param expected_nonce Expected nonce saved before redirect.
/// @param claims Parsed ID token claims.
/// @param now_epoch_seconds Current Unix timestamp in seconds.
/// @return Success or permission_denied/invalid_argument error.
[[nodiscard]] auto validate_oidc_callback(const OidcProviderConfig& config,
                                          std::string_view expected_state,
                                          std::string_view callback_state,
                                          std::string_view expected_nonce,
                                          const OidcIdTokenClaims& claims,
                                          std::int64_t now_epoch_seconds) -> Result<void>;

/// @brief Resolves an existing OIDC identity, links a verified matching-domain account, or creates one.
/// @param tx Active cms_auth database transaction.
/// @param config Provider configuration including organization allowed_domains.
/// @param expected_state Expected CSRF state.
/// @param callback_state Callback CSRF state.
/// @param expected_nonce Expected ID token nonce.
/// @param claims Verified ID token claims.
/// @param now_epoch_seconds Current Unix timestamp in seconds.
/// @param default_learner_caps Default capability strings applied when provisioning a new learner.
/// @return Resolved principal UUID and linkage flags, or error.
[[nodiscard]] auto resolve_or_link_oidc_identity(
    db::PgTransaction& tx, const OidcProviderConfig& config, std::string_view expected_state,
    std::string_view callback_state, std::string_view expected_nonce,
    const OidcIdTokenClaims& claims, std::int64_t now_epoch_seconds,
    std::span<const std::string> default_learner_caps = {}) -> Result<OidcLinkResult>;

/// @brief Mints a Layer 3 PASETO v4.public assertion enforcing caller allowlist and 300s TTL cap.
/// @param keypair Ed25519 signing keypair.
/// @param kid Signing key identifier written to footer.
/// @param input Assertion mint parameters.
/// @return Minted PASETO v4.public assertion or error.
[[nodiscard]] auto mint_service_assertion(const crypto::Ed25519Keypair& keypair,
                                          std::string_view kid,
                                          const MintServiceAssertionInput& input)
    -> Result<MintedAssertion>;

/// @brief Loads the active unsealed signing_keys Ed25519 key and mints a PASETO v4.public assertion.
/// @param tx Active cms_auth database transaction.
/// @param sealer Envelope sealer holding the matching master key ring.
/// @param input Assertion mint parameters.
/// @return Minted PASETO v4.public assertion or error.
[[nodiscard]] auto mint_service_assertion_from_db(db::PgTransaction& tx,
                                                  const crypto::EnvelopeSealer& sealer,
                                                  const MintServiceAssertionInput& input)
    -> Result<MintedAssertion>;

/// @brief Atomically tombstones a principal, deletes credentials, wipes session PII, and enqueues AccountClosedEvent.
/// @param tx Active cms_auth database transaction.
/// @param input Erasure request details and optional request/trace propagation fields.
/// @return Closure timestamp and enqueued outbox event UUID, or error.
[[nodiscard]] auto close_account(db::PgTransaction& tx, const CloseAccountInput& input)
    -> Result<CloseAccountResult>;

}  // namespace cms::auth
