#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/auth/api_credentials.hpp>
#include <cms/auth/challenge_store.hpp>
#include <cms/auth/oidc_client.hpp>
#include <cms/auth/oidc_paseto.hpp>
#include <cms/auth/password_mfa.hpp>
#include <cms/auth/session_store.hpp>
#include <cms/authz/policy.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

/// @brief Service-wide auth flow configuration independent of process env parsing.
struct AuthFlowConfig {
  std::string webauthn_rp_id;
  std::string webauthn_origin;
  bool webauthn_require_uv{true};
  std::string assertion_issuer{"cms-auth"};
  std::string oauth_audience{"cms-api"};
  std::string signing_kid{"cms-auth-k1"};
  std::vector<std::string> default_learner_caps;
  std::vector<OidcProviderRuntimeConfig> oidc_providers;
  std::int64_t login_challenge_ttl_seconds{300};
  std::int64_t oidc_state_ttl_seconds{600};
  std::size_t oidc_max_providers{32};
};

/// @brief Resolved principal profile returned by ResolvePrincipal.
struct ResolvedPrincipal {
  std::string principal_id;
  std::string display_name;
  std::string email;
  std::string status;
  std::string preferred_locale;
  authz::ActorKind kind{authz::ActorKind::unspecified};
  authz::CapabilityMask capabilities;
};

/// @brief Password login outcome: either an issued session or a pending TOTP challenge.
struct PasswordLoginOutcome {
  bool requires_totp{false};
  std::string challenge_id;
  IssuedSession session;
};

/// @brief Issued challenge id and browser-facing WebAuthn options JSON.
struct PasskeyChallengeStart {
  std::string challenge_id;
  std::string public_key_options_json;
};

/// @brief Started OIDC authorization redirect.
struct OidcBeginOutcome {
  std::string authorization_url;
  std::string state;
  std::int64_t expires_at_epoch{0};
};

/// @brief Completed OIDC callback outcome.
struct OidcCallbackOutcome {
  IssuedSession session;
  bool newly_provisioned{false};
};

/// @brief Credential kind requested by IntrospectApiCredential.
enum class ApiCredentialKind : std::uint8_t {
  unspecified = 0,
  pat = 1,
  oauth_jwt = 2,
};

/// @brief Introspection outcome for PAT or OAuth JWT credentials.
struct ApiIntrospectionOutcome {
  bool active{false};
  std::string token_id;
  std::string principal_id;
  std::string display_name;
  std::string preferred_locale;
  authz::ActorKind actor_kind{authz::ActorKind::unspecified};
  authz::CapabilityMask effective_caps;
  std::int64_t expires_at_epoch{0};
  std::string failure_reason;
};

/// @brief Finds a configured OIDC provider by id, or nullptr when unknown.
[[nodiscard]] auto find_oidc_provider(const AuthFlowConfig& config, std::string_view provider_id)
    -> const OidcProviderRuntimeConfig*;

/// @brief Loads a principal profile by UUID.
[[nodiscard]] auto resolve_principal(db::PgTransaction& tx, std::string_view principal_id)
    -> Result<ResolvedPrincipal>;

/// @brief Verifies email/password and issues a session or a TOTP login challenge.
[[nodiscard]] auto password_login(db::PgTransaction& tx, std::string_view email,
                                  std::string_view password, std::string_view user_agent,
                                  std::optional<std::string_view> client_ip,
                                  const SessionConfig& session_config = {})
    -> Result<PasswordLoginOutcome>;

/// @brief Verifies a TOTP or recovery code against an already-burned login challenge record.
///
/// The caller burns the challenge in its own short committed transaction first
/// (consume_challenge); a failed verification here rolls back any session write while the
/// challenge stays burned.
[[nodiscard]] auto verify_totp_login(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                     const ChallengeRecord& challenge, std::string_view code,
                                     bool is_recovery_code, TotpReplayGuard* replay_guard,
                                     std::string_view user_agent,
                                     std::optional<std::string_view> client_ip,
                                     const SessionConfig& session_config = {})
    -> Result<IssuedSession>;

/// @brief Begins a WebAuthn passkey registration challenge for an active principal.
[[nodiscard]] auto begin_passkey_registration(db::PgTransaction& tx, std::string_view principal_id,
                                              const AuthFlowConfig& config)
    -> Result<PasskeyChallengeStart>;

/// @brief Verifies and stores a passkey registration attestation for a burned challenge record.
[[nodiscard]] auto finish_passkey_registration(db::PgTransaction& tx, std::string_view principal_id,
                                               const ChallengeRecord& challenge,
                                               std::string_view attestation_json,
                                               std::string_view friendly_name,
                                               const AuthFlowConfig& config)
    -> Result<std::string>;

/// @brief Begins a WebAuthn assertion challenge for passwordless login.
[[nodiscard]] auto begin_passkey_assertion(db::PgTransaction& tx, std::string_view email,
                                           const AuthFlowConfig& config)
    -> Result<PasskeyChallengeStart>;

/// @brief Verifies a passkey assertion for a burned challenge record and issues a browser session.
[[nodiscard]] auto finish_passkey_assertion(db::PgTransaction& tx, const ChallengeRecord& challenge,
                                            std::string_view assertion_json,
                                            std::string_view user_agent,
                                            std::optional<std::string_view> client_ip,
                                            const AuthFlowConfig& config,
                                            const SessionConfig& session_config = {})
    -> Result<IssuedSession>;

/// @brief Starts an OIDC authorize redirect and stores single-use state, nonce, and PKCE verifier.
[[nodiscard]] auto begin_oidc_authorize(db::PgTransaction& tx, const AuthFlowConfig& config,
                                        std::string_view provider_id, std::string_view redirect_uri,
                                        std::string_view return_to,
                                        std::optional<std::string_view> client_ip)
    -> Result<OidcBeginOutcome>;

/// @brief Phase 1 of a callback: consume single-use state and validate optional bound inputs.
///
/// Runs in a short transaction so a slow identity provider is never contacted while the
/// transaction (and its idle-in-transaction timeout) is open.
[[nodiscard]] auto consume_oidc_callback_state(db::PgTransaction& tx, const AuthFlowConfig& config,
                                               std::string_view provider_id,
                                               std::string_view state,
                                               std::string_view nonce_input,
                                               std::string_view pkce_verifier_input)
    -> Result<OidcStateRecord>;

/// @brief Phase 2 (no open transaction): exchange the code over HTTPS and verify the ID token.
[[nodiscard]] auto exchange_oidc_callback_token(const AuthFlowConfig& config,
                                                OidcHttpClient& http,
                                                OidcIdTokenVerifier& verifier,
                                                const OidcStateRecord& record,
                                                std::string_view authorization_code,
                                                std::int64_t now_epoch_seconds)
    -> Result<OidcIdTokenClaims>;

/// @brief Phase 3: link or provision the verified identity and issue the browser session.
[[nodiscard]] auto complete_oidc_callback(db::PgTransaction& tx, const AuthFlowConfig& config,
                                          std::string_view state_plain,
                                          const OidcStateRecord& record,
                                          const OidcIdTokenClaims& claims,
                                          std::string_view user_agent,
                                          std::optional<std::string_view> client_ip,
                                          const SessionConfig& session_config = {})
    -> Result<OidcCallbackOutcome>;

/// @brief Ensures an active signing key exists, creating one with @p preferred_kid when absent.
///
/// Safe to call on every startup against an existing database: an existing active row is reused
/// with the same key material, and a concurrent insert of @p preferred_kid resolves to the stored
/// row instead of failing on the primary key. An active row that cannot be unsealed is reported
/// as an error, never treated as absent.
[[nodiscard]] auto ensure_signing_key(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                      std::string_view preferred_kid)
    -> Result<UnsealedSigningKey>;

/// @brief Creates a PAT for an active principal enforcing the 366-day lifetime cap.
[[nodiscard]] auto create_pat_for_caller(db::PgTransaction& tx, std::string_view principal_id,
                                         std::string_view label,
                                         std::span<const std::string> scopes,
                                         std::int64_t expires_at_epoch) -> Result<IssuedPat>;

/// @brief Introspects a PAT or OAuth JWT credential with live capability intersection.
[[nodiscard]] auto introspect_api_credential(db::PgTransaction& tx,
                                             const crypto::EnvelopeSealer& sealer,
                                             std::string_view bearer_token,
                                             ApiCredentialKind expected_kind,
                                             const AuthFlowConfig& config)
    -> Result<ApiIntrospectionOutcome>;

/// @brief Exchanges an OAuth authorization code or refresh token for tokens.
[[nodiscard]] auto exchange_oauth_credential(
    db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer, std::string_view grant_type,
    std::string_view client_id, std::string_view code, std::string_view redirect_uri,
    std::string_view code_verifier, std::string_view refresh_token,
    const AuthFlowConfig& config) -> Result<OAuthExchangeResult>;

/// @brief Mints a PASETO assertion for a verified caller peer SAN and target service.
[[nodiscard]] auto mint_assertion_for_caller(
    db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer, const AuthFlowConfig& config,
    std::string_view caller_peer_san, std::string_view target_service,
    std::string_view subject_id, authz::ActorKind actor_kind, authz::CapabilityMask caps,
    std::int32_t ttl_seconds, std::string_view session_id = "",
    std::string_view credential_id = "") -> Result<MintedAssertion>;

}  // namespace cms::auth
