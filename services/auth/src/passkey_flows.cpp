#include <cms/auth/principal_flows.hpp>

#include <array>
#include <vector>

#include <cms/auth/base64url.hpp>
#include <cms/auth/challenge_store.hpp>
#include <cms/auth/json_lite.hpp>
#include <cms/auth/uuid.hpp>
#include <cms/auth/webauthn_json.hpp>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

constexpr std::size_t MAX_LISTED_CREDENTIALS = 20;
constexpr std::size_t MAX_FRIENDLY_NAME = 128;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto denied(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

auto load_credential_ids(db::PgTransaction& tx, std::string_view principal_id)
    -> Result<std::vector<std::string>> {
  constexpr std::string_view sql =
      "SELECT credential_id FROM webauthn_credentials"
      " WHERE principal_id = $1::uuid ORDER BY created_at DESC LIMIT 20";
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  std::vector<std::string> out;
  for (int row = 0; row < res->row_count(); ++row) {
    auto bytes = res->bytea(row, 0);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }
    out.push_back(encode_b64url(as_u8_span(*bytes)));
    if (out.size() >= MAX_LISTED_CREDENTIALS) {
      break;
    }
  }
  return out;
}

auto append_credential_list(std::string& json, const std::vector<std::string>& ids) {
  json.push_back('[');
  for (std::size_t i = 0; i < ids.size(); ++i) {
    if (i > 0) {
      json.push_back(',');
    }
    json.append("{\"type\":\"public-key\",\"id\":\"");
    json.append(json_escape(ids[i]));
    json.append("\"}");
  }
  json.push_back(']');
}

auto build_registration_options(const AuthFlowConfig& config, const ResolvedPrincipal& principal,
                                const std::array<std::uint8_t, CHALLENGE_BYTES>& challenge,
                                const std::vector<std::string>& existing) -> std::string {
  const std::string user_id = encode_b64url(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(principal.principal_id.data()),
                                    principal.principal_id.size()));
  std::string json = "{\"challenge\":\"";
  json.append(json_escape(encode_b64url(challenge)));
  json.append("\",\"rp\":{\"id\":\"");
  json.append(json_escape(config.webauthn_rp_id));
  json.append("\",\"name\":\"CMS Learn\"},\"user\":{\"id\":\"");
  json.append(json_escape(user_id));
  json.append("\",\"name\":\"");
  json.append(json_escape(principal.email));
  json.append("\",\"displayName\":\"");
  json.append(json_escape(principal.display_name));
  json.append("\"},\"pubKeyCredParams\":[{\"type\":\"public-key\",\"alg\":-7},"
              "{\"type\":\"public-key\",\"alg\":-8}],\"timeout\":60000,\"excludeCredentials\":");
  append_credential_list(json, existing);
  json.append(",\"authenticatorSelection\":{\"residentKey\":\"preferred\",\"userVerification\":\"");
  json.append(config.webauthn_require_uv ? "required" : "discouraged");
  json.append("\"}}");
  return json;
}

auto build_assertion_options(const AuthFlowConfig& config,
                             const std::array<std::uint8_t, CHALLENGE_BYTES>& challenge,
                             const std::vector<std::string>& allowed) -> std::string {
  std::string json = "{\"challenge\":\"";
  json.append(json_escape(encode_b64url(challenge)));
  json.append("\",\"rpId\":\"");
  json.append(json_escape(config.webauthn_rp_id));
  json.append("\",\"allowCredentials\":");
  append_credential_list(json, allowed);
  json.append(",\"timeout\":60000,\"userVerification\":\"");
  json.append(config.webauthn_require_uv ? "required" : "discouraged");
  json.append("\"}");
  return json;
}

auto validate_webauthn_config(const AuthFlowConfig& config) -> Result<void> {
  if (config.webauthn_rp_id.empty() || !config.webauthn_origin.starts_with("https://")) {
    return std::unexpected(invalid("WebAuthn RP id and HTTPS origin must be configured"));
  }
  return {};
}

auto lookup_active_principal_id_by_email(db::PgTransaction& tx, std::string_view email)
    -> Result<std::optional<std::string>> {
  const std::string normalized = detail::ascii_lower(detail::trim_copy(email));
  if (normalized.empty() || normalized.size() > 320) {
    return std::optional<std::string>{};
  }
  constexpr std::string_view sql =
      "SELECT id::text FROM principals"
      " WHERE lower(email) = lower($1) AND status = 'active' LIMIT 1";
  const std::array<db::PgParam, 1> params{db::PgParam::text(normalized)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{std::string(res->text(0, 0))};
}

}  // namespace

auto begin_passkey_registration(db::PgTransaction& tx, std::string_view principal_id,
                                const AuthFlowConfig& config)
    -> Result<PasskeyChallengeStart> {
  if (auto valid = validate_webauthn_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  auto principal = detail::load_principal(tx, principal_id);
  if (!principal) {
    return std::unexpected(principal.error());
  }
  if (principal->status != "active") {
    return std::unexpected(denied("principal is not active"));
  }
  auto challenge = generate_webauthn_challenge();
  if (!challenge) {
    return std::unexpected(challenge.error());
  }
  auto existing = load_credential_ids(tx, principal_id);
  if (!existing) {
    return std::unexpected(existing.error());
  }
  auto challenge_id = create_challenge(tx, ChallengeKind::passkey_register, principal_id,
                                       *challenge, config.login_challenge_ttl_seconds);
  if (!challenge_id) {
    return std::unexpected(challenge_id.error());
  }
  PasskeyChallengeStart out;
  out.challenge_id = std::move(*challenge_id);
  out.public_key_options_json =
      build_registration_options(config, *principal, *challenge, *existing);
  return out;
}

auto finish_passkey_registration(db::PgTransaction& tx, std::string_view principal_id,
                                 const ChallengeRecord& challenge, std::string_view attestation_json,
                                 std::string_view friendly_name, const AuthFlowConfig& config)
    -> Result<std::string> {
  if (auto valid = validate_webauthn_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(invalid("invalid principal_id UUID"));
  }
  if (challenge.kind != ChallengeKind::passkey_register) {
    return std::unexpected(invalid("challenge is not a passkey registration challenge"));
  }
  if (!challenge.principal_id ||
      !detail::constant_time_equal(*challenge.principal_id, principal_id)) {
    return std::unexpected(denied("passkey registration challenge principal mismatch"));
  }
  auto parsed = parse_attestation_json(attestation_json);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  auto auth_data = validate_webauthn_registration(challenge.challenge, config.webauthn_origin,
                                                  config.webauthn_rp_id, parsed->client_data_json,
                                                  parsed->authenticator_data,
                                                  config.webauthn_require_uv);
  if (!auth_data) {
    return std::unexpected(auth_data.error());
  }
  std::string name = detail::trim_copy(friendly_name);
  if (name.empty()) {
    name = "Passkey";
  }
  if (name.size() > MAX_FRIENDLY_NAME || detail::is_blank(name)) {
    return std::unexpected(invalid("passkey friendly_name must be 1..128 chars"));
  }
  auto stored = store_webauthn_credential(tx, principal_id, parsed->credential_id,
                                          parsed->public_key_cose, parsed->sign_count, name);
  if (!stored) {
    return std::unexpected(stored.error());
  }
  return encode_b64url(parsed->credential_id);
}

auto begin_passkey_assertion(db::PgTransaction& tx, std::string_view email,
                             const AuthFlowConfig& config) -> Result<PasskeyChallengeStart> {
  if (auto valid = validate_webauthn_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  auto challenge = generate_webauthn_challenge();
  if (!challenge) {
    return std::unexpected(challenge.error());
  }
  std::optional<std::string> principal_id;
  std::vector<std::string> allowed;
  auto found = lookup_active_principal_id_by_email(tx, email);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (found->has_value()) {
    principal_id = *found;
    auto ids = load_credential_ids(tx, *principal_id);
    if (!ids) {
      return std::unexpected(ids.error());
    }
    allowed = std::move(*ids);
  }
  auto challenge_id = create_challenge(tx, ChallengeKind::passkey_assertion, principal_id,
                                       *challenge, config.login_challenge_ttl_seconds);
  if (!challenge_id) {
    return std::unexpected(challenge_id.error());
  }
  PasskeyChallengeStart out;
  out.challenge_id = std::move(*challenge_id);
  out.public_key_options_json = build_assertion_options(config, *challenge, allowed);
  return out;
}

auto finish_passkey_assertion(db::PgTransaction& tx, const ChallengeRecord& challenge,
                              std::string_view assertion_json, std::string_view user_agent,
                              std::optional<std::string_view> client_ip,
                              const AuthFlowConfig& config,
                              const SessionConfig& session_config) -> Result<IssuedSession> {
  if (auto valid = validate_webauthn_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  if (challenge.kind != ChallengeKind::passkey_assertion) {
    return std::unexpected(invalid("challenge is not a passkey assertion challenge"));
  }
  auto parsed = parse_assertion_json(assertion_json);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  auto verified = verify_and_update_webauthn_assertion(
      tx, parsed->credential_id, challenge.challenge, config.webauthn_origin,
      config.webauthn_rp_id, parsed->client_data_json, parsed->authenticator_data,
      parsed->signature, config.webauthn_require_uv);
  if (!verified) {
    return std::unexpected(verified.error());
  }
  if (challenge.principal_id &&
      !detail::constant_time_equal(*challenge.principal_id, verified->principal_id)) {
    return std::unexpected(denied("passkey assertion principal mismatch"));
  }
  return create_session(tx, verified->principal_id, user_agent, client_ip, session_config);
}

}  // namespace cms::auth
