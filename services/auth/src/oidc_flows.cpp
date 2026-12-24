#include <cms/auth/principal_flows.hpp>

#include <cms/auth/base64url.hpp>
#include <cms/auth/challenge_store.hpp>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

constexpr std::size_t MAX_RETURN_TO_BYTES = 512;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto denied(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

auto validate_return_to(std::string_view return_to) -> Result<void> {
  if (return_to.size() > MAX_RETURN_TO_BYTES || return_to.find('\r') != std::string_view::npos ||
      return_to.find('\n') != std::string_view::npos) {
    return std::unexpected(invalid("OIDC return_to is malformed or too long"));
  }
  return {};
}

}  // namespace

auto find_oidc_provider(const AuthFlowConfig& config, std::string_view provider_id)
    -> const OidcProviderRuntimeConfig* {
  if (provider_id.empty()) {
    return nullptr;
  }
  for (const auto& provider : config.oidc_providers) {
    if (provider.provider_id == provider_id) {
      return &provider;
    }
  }
  return nullptr;
}

auto begin_oidc_authorize(db::PgTransaction& tx, const AuthFlowConfig& config,
                          std::string_view provider_id, std::string_view redirect_uri,
                          std::string_view return_to, std::optional<std::string_view> client_ip)
    -> Result<OidcBeginOutcome> {
  const auto* provider = find_oidc_provider(config, provider_id);
  if (provider == nullptr) {
    return std::unexpected(Error::make(ErrorCode::not_found, "unknown OIDC provider"));
  }
  if (auto valid = validate_return_to(return_to); !valid) {
    return std::unexpected(valid.error());
  }
  if (!redirect_uri.empty() && redirect_uri != provider->redirect_uri) {
    return std::unexpected(denied("OIDC redirect_uri does not match registered callback"));
  }
  auto state = random_b64url(32);
  auto nonce = random_b64url(32);
  auto verifier = random_b64url(64);
  if (!state || !nonce || !verifier) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC state generation failed"));
  }
  auto challenge = compute_pkce_s256_challenge(*verifier);
  if (!challenge) {
    return std::unexpected(challenge.error());
  }
  const OidcStateRecord record{provider->provider_id, provider->redirect_uri, std::string(return_to),
                               *nonce, *verifier};
  if (auto stored = create_oidc_state(tx, *state, record, config.oidc_state_ttl_seconds, client_ip);
      !stored) {
    return std::unexpected(stored.error());
  }
  auto url = build_oidc_authorize_url(*provider, *state, *nonce, *challenge);
  if (!url) {
    return std::unexpected(url.error());
  }
  auto now = db_now_epoch(tx);
  if (!now) {
    return std::unexpected(now.error());
  }
  return OidcBeginOutcome{std::move(*url), std::move(*state),
                          *now + config.oidc_state_ttl_seconds};
}

auto consume_oidc_callback_state(db::PgTransaction& tx, const AuthFlowConfig& config,
                                 std::string_view provider_id, std::string_view state,
                                 std::string_view nonce_input, std::string_view pkce_verifier_input)
    -> Result<OidcStateRecord> {
  (void)config;
  auto record = consume_oidc_state(tx, state);
  if (!record) {
    return std::unexpected(record.error());
  }
  if (!provider_id.empty() && provider_id != record->provider_id) {
    return std::unexpected(denied("OIDC provider does not match pending state"));
  }
  if (!nonce_input.empty() && !detail::constant_time_equal(nonce_input, record->nonce)) {
    return std::unexpected(denied("OIDC nonce does not match pending state"));
  }
  if (!pkce_verifier_input.empty() &&
      !detail::constant_time_equal(pkce_verifier_input, record->pkce_verifier)) {
    return std::unexpected(denied("OIDC PKCE verifier does not match pending state"));
  }
  return *record;
}

auto exchange_oidc_callback_token(const AuthFlowConfig& config, OidcHttpClient& http,
                                  OidcIdTokenVerifier& verifier, const OidcStateRecord& record,
                                  std::string_view authorization_code,
                                  std::int64_t now_epoch_seconds) -> Result<OidcIdTokenClaims> {
  if (authorization_code.empty()) {
    return std::unexpected(invalid("OIDC authorization_code is empty"));
  }
  const auto* provider = find_oidc_provider(config, record.provider_id);
  if (provider == nullptr) {
    return std::unexpected(Error::make(ErrorCode::not_found, "unknown OIDC provider"));
  }
  auto token = exchange_oidc_code(http, *provider, authorization_code, record.redirect_uri,
                                  record.pkce_verifier);
  if (!token) {
    return std::unexpected(token.error());
  }
  auto claims = verifier.verify(*provider, token->id_token, now_epoch_seconds);
  if (!claims) {
    return std::unexpected(claims.error());
  }
  return *claims;
}

auto complete_oidc_callback(db::PgTransaction& tx, const AuthFlowConfig& config,
                            std::string_view state_plain,
                            const OidcStateRecord& record, const OidcIdTokenClaims& claims,
                            std::string_view user_agent, std::optional<std::string_view> client_ip,
                            const SessionConfig& session_config) -> Result<OidcCallbackOutcome> {
  const auto* provider = find_oidc_provider(config, record.provider_id);
  if (provider == nullptr) {
    return std::unexpected(Error::make(ErrorCode::not_found, "unknown OIDC provider"));
  }
  auto now = db_now_epoch(tx);
  if (!now) {
    return std::unexpected(now.error());
  }
  // State was consumed in its own short transaction; the oidc_identities principal/subject
  // uniqueness keeps a concurrent duplicate callback from linking twice.
  auto link = resolve_or_link_oidc_identity(tx, provider->to_library_config(), state_plain,
                                            state_plain, record.nonce, claims, *now,
                                            config.default_learner_caps);
  if (!link) {
    return std::unexpected(link.error());
  }
  auto session = create_session(tx, link->principal_id, user_agent, client_ip, session_config);
  if (!session) {
    return std::unexpected(session.error());
  }
  return OidcCallbackOutcome{std::move(*session), link->newly_provisioned};
}

}  // namespace cms::auth
