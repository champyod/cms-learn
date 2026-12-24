#include <cms/auth/principal_flows.hpp>

#include <algorithm>
#include <array>

#include <cms/auth/challenge_store.hpp>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto denied(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

}  // namespace

auto resolve_principal(db::PgTransaction& tx, std::string_view principal_id)
    -> Result<ResolvedPrincipal> {
  return detail::load_principal(tx, principal_id);
}

auto password_login(db::PgTransaction& tx, std::string_view email, std::string_view password,
                    std::string_view user_agent, std::optional<std::string_view> client_ip,
                    const SessionConfig& session_config) -> Result<PasswordLoginOutcome> {
  const std::string normalized = detail::ascii_lower(detail::trim_copy(email));
  if (normalized.empty() || normalized.size() > 320 || password.empty()) {
    return std::unexpected(denied("invalid credentials"));
  }
  constexpr std::string_view sql =
      "SELECT p.id::text, COALESCE(p.password_hash, ''), p.status,"
      "       EXISTS (SELECT 1 FROM totp_factors tf"
      "               WHERE tf.principal_id = p.id AND tf.enabled)::text"
      " FROM principals p"
      " WHERE lower(p.email) = lower($1) AND p.status <> 'closed'"
      " LIMIT 1";
  const std::array<db::PgParam, 1> params{db::PgParam::text(normalized)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(denied("invalid credentials"));
  }
  if (res->text(0, 2) != "active") {
    return std::unexpected(denied("principal is not active"));
  }
  const std::string stored_hash(res->text(0, 1));
  if (stored_hash.empty() || !verify_password(stored_hash, password)) {
    return std::unexpected(denied("invalid credentials"));
  }
  const std::string principal_id(res->text(0, 0));
  const bool totp_enabled = res->text(0, 3) == "t" || res->text(0, 3) == "true";
  PasswordLoginOutcome out;
  if (totp_enabled) {
    auto challenge = generate_webauthn_challenge();
    if (!challenge) {
      return std::unexpected(challenge.error());
    }
    auto challenge_id = create_challenge(tx, ChallengeKind::totp_login, principal_id, *challenge,
                                         CHALLENGE_TTL_SECONDS, user_agent, client_ip);
    if (!challenge_id) {
      return std::unexpected(challenge_id.error());
    }
    out.requires_totp = true;
    out.challenge_id = std::move(*challenge_id);
    return out;
  }
  auto session = create_session(tx, principal_id, user_agent, client_ip, session_config);
  if (!session) {
    return std::unexpected(session.error());
  }
  out.session = std::move(*session);
  return out;
}

auto verify_totp_login(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                       const ChallengeRecord& challenge, std::string_view code,
                       bool is_recovery_code, TotpReplayGuard* replay_guard,
                       std::string_view user_agent, std::optional<std::string_view> client_ip,
                       const SessionConfig& session_config) -> Result<IssuedSession> {
  if (challenge.kind != ChallengeKind::totp_login) {
    return std::unexpected(invalid("challenge is not a TOTP login challenge"));
  }
  if (!challenge.principal_id || detail::is_blank(code)) {
    return std::unexpected(invalid("TOTP challenge or code is incomplete"));
  }
  const std::string& principal_id = *challenge.principal_id;
  if (is_recovery_code) {
    auto consumed = consume_recovery_code(tx, principal_id, code);
    if (!consumed) {
      return std::unexpected(consumed.error());
    }
  } else {
    auto now = db_now_epoch(tx);
    if (!now) {
      return std::unexpected(now.error());
    }
    auto step = verify_totp_factor(tx, sealer, principal_id, code, *now, std::nullopt, replay_guard);
    if (!step) {
      return std::unexpected(step.error());
    }
  }
  return create_session(tx, principal_id, user_agent, client_ip, session_config);
}

}  // namespace cms::auth
