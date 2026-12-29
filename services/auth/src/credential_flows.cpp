#include <cms/auth/principal_flows.hpp>

#include <algorithm>
#include <array>

#include <cms/auth/base64url.hpp>
#include <cms/auth/challenge_store.hpp>
#include <cms/auth/json_lite.hpp>
#include <cms/auth/san.hpp>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

constexpr std::int64_t DEFAULT_PAT_TTL_SECONDS = 90LL * 86400LL;
constexpr std::size_t MAX_SCOPE_BYTES = 4096;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto split_scopes(std::string_view scope_text) -> std::vector<std::string> {
  std::vector<std::string> out;
  std::size_t pos = 0;
  while (pos < scope_text.size()) {
    while (pos < scope_text.size() && scope_text[pos] == ' ') {
      ++pos;
    }
    const std::size_t start = pos;
    while (pos < scope_text.size() && scope_text[pos] != ' ') {
      ++pos;
    }
    if (pos > start) {
      out.emplace_back(scope_text.substr(start, pos - start));
    }
  }
  return out;
}

auto decode_jwt_kid(std::string_view token) -> Result<std::string> {
  const std::size_t dot = token.find('.');
  if (dot == std::string_view::npos || dot == 0) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "malformed JWT"));
  }
  auto header_bytes = decode_b64url(token.substr(0, dot));
  if (!header_bytes) {
    return std::unexpected(header_bytes.error());
  }
  auto header = parse_json(std::string_view(reinterpret_cast<const char*>(header_bytes->data()),
                                             header_bytes->size()));
  if (!header || !header->is_object()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "malformed JWT header"));
  }
  auto alg = header->string_at("alg");
  auto kid = header->string_at("kid");
  if (!alg || *alg != "EdDSA" || !kid || kid->empty() || kid->size() > 128) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "JWT header alg or kid invalid"));
  }
  return *kid;
}

auto fill_principal_fields(db::PgTransaction& tx, ApiIntrospectionOutcome& out)
    -> Result<void> {
  auto principal = detail::load_principal(tx, out.principal_id);
  if (!principal) {
    return std::unexpected(principal.error());
  }
  out.display_name = principal->display_name;
  out.preferred_locale = principal->preferred_locale;
  return {};
}

auto introspect_pat_credential(db::PgTransaction& tx, std::string_view bearer_token,
                               ApiIntrospectionOutcome& out) -> Result<void> {
  auto result = introspect_pat(tx, bearer_token);
  if (!result) {
    return std::unexpected(result.error());
  }
  if (!result->active) {
    out.failure_reason = result->failure_reason;
    return {};
  }
  out.active = true;
  out.token_id = result->token_id;
  out.principal_id = result->principal_id;
  out.actor_kind = result->actor_kind;
  out.effective_caps = result->effective_caps;
  out.expires_at_epoch = result->expires_at_epoch;
  if (auto filled = fill_principal_fields(tx, out); !filled) {
    return std::unexpected(filled.error());
  }
  return {};
}

auto introspect_oauth_credential(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                 std::string_view bearer_token, const AuthFlowConfig& config,
                                 ApiIntrospectionOutcome& out) -> Result<void> {
  if (bearer_token.size() > MAX_SCOPE_BYTES) {
    out.failure_reason = "jwt_too_large";
    return {};
  }
  auto kid = decode_jwt_kid(bearer_token);
  if (!kid) {
    out.failure_reason = "jwt_header_invalid";
    return {};
  }
  auto key = load_signing_key_by_kid(tx, sealer, *kid);
  if (!key) {
    out.failure_reason = key.error().code == ErrorCode::not_found ? "jwt_unknown_kid"
                                                                  : "jwt_signing_key_error";
    return {};
  }
  auto now = db_now_epoch(tx);
  if (!now) {
    return std::unexpected(now.error());
  }
  auto claims = verify_eddsa_jwt(key->keypair.public_key(), *kid, bearer_token, *now,
                                 config.assertion_issuer, config.oauth_audience);
  if (!claims) {
    out.failure_reason = "jwt_invalid";
    return {};
  }
  auto principal = detail::load_principal(tx, claims->sub);
  if (!principal) {
    if (principal.error().code == ErrorCode::not_found) {
      out.failure_reason = "principal_not_found";
      return {};
    }
    return std::unexpected(principal.error());
  }
  if (principal->status != "active") {
    out.failure_reason = "principal_inactive";
    return {};
  }
  const auto token_scopes = split_scopes(claims->scope);
  auto token_mask = authz::parse_capability_mask(token_scopes);
  if (!token_mask) {
    out.failure_reason = "jwt_scope_invalid";
    return {};
  }
  out.active = true;
  out.token_id = claims->jti;
  out.principal_id = principal->principal_id;
  out.display_name = principal->display_name;
  out.preferred_locale = principal->preferred_locale;
  out.actor_kind = principal->kind;
  out.effective_caps = authz::effective_capabilities(principal->capabilities, *token_mask);
  out.expires_at_epoch = claims->exp;
  return {};
}

}  // namespace

auto ensure_signing_key(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                        std::string_view preferred_kid) -> Result<UnsealedSigningKey> {
  // An active row that cannot be unsealed must fail loudly, never look absent: the sealer reports
  // an unknown master key id as not_found, the same class as "no active row".
  constexpr std::string_view exists_sql =
      "SELECT EXISTS (SELECT 1 FROM signing_keys WHERE active = true)::text";
  auto exists = tx.exec_params(exists_sql, {});
  if (!exists) {
    return std::unexpected(exists.error());
  }
  if (exists->text(0, 0) == "t" || exists->text(0, 0) == "true") {
    return load_active_signing_key(tx, sealer);
  }
  if (preferred_kid.empty()) {
    return std::unexpected(invalid("preferred signing key id is empty"));
  }
  auto created = create_signing_key_if_absent(tx, sealer, preferred_kid, 1);
  if (!created) {
    return std::unexpected(created.error());
  }
  return load_active_signing_key(tx, sealer);
}

auto create_pat_for_caller(db::PgTransaction& tx, std::string_view principal_id,
                           std::string_view label, std::span<const std::string> scopes,
                           std::int64_t expires_at_epoch) -> Result<IssuedPat> {
  auto now = db_now_epoch(tx);
  if (!now) {
    return std::unexpected(now.error());
  }
  const std::int64_t ttl =
      expires_at_epoch == 0 ? DEFAULT_PAT_TTL_SECONDS : expires_at_epoch - *now;
  if (ttl <= 0 || ttl > MAX_PAT_TTL_SECONDS) {
    return std::unexpected(invalid("PAT expires_at must be in the future and within 366 days"));
  }
  return create_pat(tx, principal_id, detail::trim_copy(label), scopes, ttl);
}

auto introspect_api_credential(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                               std::string_view bearer_token, ApiCredentialKind expected_kind,
                               const AuthFlowConfig& config) -> Result<ApiIntrospectionOutcome> {
  ApiIntrospectionOutcome out;
  if (bearer_token.empty() || bearer_token.size() > MAX_SCOPE_BYTES) {
    out.failure_reason = "empty_or_oversized_token";
    return out;
  }
  const bool looks_like_pat = bearer_token.starts_with("cmsl_pat_");
  const bool use_pat = expected_kind == ApiCredentialKind::pat ||
                       (expected_kind == ApiCredentialKind::unspecified && looks_like_pat);
  if (use_pat) {
    if (auto res = introspect_pat_credential(tx, bearer_token, out); !res) {
      return std::unexpected(res.error());
    }
    return out;
  }
  if (expected_kind == ApiCredentialKind::oauth_jwt ||
      expected_kind == ApiCredentialKind::unspecified) {
    if (auto res = introspect_oauth_credential(tx, sealer, bearer_token, config, out); !res) {
      return std::unexpected(res.error());
    }
    return out;
  }
  return std::unexpected(invalid("unsupported credential kind"));
}

auto exchange_oauth_credential(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                               std::string_view grant_type, std::string_view client_id,
                               std::string_view code, std::string_view redirect_uri,
                               std::string_view code_verifier, std::string_view refresh_token,
                               const AuthFlowConfig& config) -> Result<OAuthExchangeResult> {
  if (grant_type == "authorization_code") {
    return exchange_authorization_code(tx, sealer, client_id, code, redirect_uri, code_verifier,
                                       config.assertion_issuer, config.oauth_audience);
  }
  if (grant_type == "refresh_token") {
    return exchange_refresh_token(tx, sealer, client_id, refresh_token, config.assertion_issuer,
                                  config.oauth_audience);
  }
  return std::unexpected(invalid("unsupported OAuth grant_type"));
}

auto mint_assertion_for_caller(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                               const AuthFlowConfig& config, std::string_view caller_peer_san,
                               std::string_view target_service, std::string_view subject_id,
                               authz::ActorKind actor_kind, authz::CapabilityMask caps,
                               std::int32_t ttl_seconds, std::string_view session_id,
                               std::string_view credential_id) -> Result<MintedAssertion> {
  if (!is_allowed_assertion_caller(caller_peer_san)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "caller is not allowed to mint assertions"));
  }
  auto target = normalize_assertion_audience(target_service);
  if (!target) {
    return std::unexpected(target.error());
  }
  if (subject_id.empty()) {
    return std::unexpected(invalid("subject id is required to mint an assertion"));
  }
  if (ttl_seconds < 0) {
    return std::unexpected(invalid("ttl_seconds must be non-negative"));
  }
  MintServiceAssertionInput input;
  input.caller_peer_san = std::string(caller_peer_san);
  input.target_service = *target;
  input.issuer = config.assertion_issuer;
  input.subject_id = std::string(subject_id);
  input.actor_kind = actor_kind;
  input.caps = caps;
  input.ttl_seconds = ttl_seconds;
  input.session_id = std::string(session_id);
  input.credential_id = std::string(credential_id);
  return mint_service_assertion_from_db(tx, sealer, input);
}

}  // namespace cms::auth
