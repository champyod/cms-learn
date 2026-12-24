#include <cms/auth/challenge_store.hpp>

#include <algorithm>
#include <array>
#include <charconv>

#include <sodium.h>

#include <cms/auth/uuid.hpp>

namespace cms::auth {
namespace {

auto sha256_bytes(std::string_view input) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> out{};
  crypto_hash_sha256(out.data(), reinterpret_cast<const unsigned char*>(input.data()),
                     input.size());
  return out;
}

auto parse_epoch(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid DB timestamp text"));
  }
  return value;
}

auto parse_kind(std::string_view text) -> Result<ChallengeKind> {
  if (text == "totp_login") {
    return ChallengeKind::totp_login;
  }
  if (text == "passkey_register") {
    return ChallengeKind::passkey_register;
  }
  if (text == "passkey_assertion") {
    return ChallengeKind::passkey_assertion;
  }
  return std::unexpected(Error::make(ErrorCode::internal, "unknown challenge kind in DB"));
}

auto decode_challenge_row(const db::PgResult& res) -> Result<ChallengeRecord> {
  ChallengeRecord out;
  out.id = std::string(res.text(0, 0));
  auto kind = parse_kind(res.text(0, 1));
  auto expires = parse_epoch(res.text(0, 4));
  if (!kind || !expires) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt challenge row"));
  }
  out.kind = *kind;
  if (!res.is_null(0, 2)) {
    out.principal_id = std::string(res.text(0, 2));
  }
  auto challenge = res.bytea(0, 3);
  if (!challenge || challenge->size() != CHALLENGE_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt challenge bytes"));
  }
  const auto bytes = as_u8_span(*challenge);
  std::copy(bytes.begin(), bytes.end(), out.challenge.begin());
  out.expires_at_epoch = *expires;
  return out;
}

}  // namespace

auto db_now_epoch(db::PgTransaction& tx) -> Result<std::int64_t> {
  auto res = tx.exec_params("SELECT EXTRACT(EPOCH FROM now())::bigint::text", {});
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "database returned no time"));
  }
  return parse_epoch(res->text(0, 0));
}

auto challenge_kind_to_string(ChallengeKind kind) -> std::string_view {
  switch (kind) {
    case ChallengeKind::totp_login:
      return "totp_login";
    case ChallengeKind::passkey_register:
      return "passkey_register";
    case ChallengeKind::passkey_assertion:
      return "passkey_assertion";
  }
  return "";
}

auto create_challenge(db::PgTransaction& tx, ChallengeKind kind,
                      std::optional<std::string_view> principal_id,
                      std::span<const std::uint8_t> challenge, std::int64_t ttl_seconds,
                      std::string_view user_agent, std::optional<std::string_view> client_ip)
    -> Result<std::string> {
  if (challenge.size() != CHALLENGE_BYTES || ttl_seconds <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid challenge input"));
  }
  if (principal_id && !is_valid_uuid_text(*principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto id = generate_uuid_v7();
  if (!id) {
    return std::unexpected(id.error());
  }
  constexpr std::string_view sql =
      "INSERT INTO auth_challenges (id, kind, principal_id, challenge, user_agent, client_ip,"
      "  expires_at)"
      " VALUES ($1::uuid, $2, $3::uuid, $4::bytea, $5, $6::inet,"
      "  now() + make_interval(secs => $7::double precision))";
  const db::PgParam principal_param = principal_id ? db::PgParam::text(*principal_id)
                                                   : db::PgParam::null();
  const db::PgParam ip_param =
      (client_ip && !client_ip->empty()) ? db::PgParam::text(*client_ip) : db::PgParam::null();
  const std::array<db::PgParam, 7> params{
      db::PgParam::text(*id),
      db::PgParam::text(challenge_kind_to_string(kind)),
      principal_param,
      db::PgParam::binary(as_byte_span(challenge)),
      db::PgParam::text(user_agent),
      ip_param,
      db::PgParam::int64(ttl_seconds),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return *id;
}

auto consume_challenge(db::PgTransaction& tx, std::string_view challenge_id, ChallengeKind kind)
    -> Result<ChallengeRecord> {
  if (!is_valid_uuid_text(challenge_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid challenge_id UUID"));
  }
  constexpr std::string_view sql =
      "UPDATE auth_challenges SET consumed_at = now()"
      " WHERE id = $1::uuid AND kind = $2 AND consumed_at IS NULL AND expires_at > now()"
      " RETURNING id::text, kind, principal_id::text, challenge,"
      "           EXTRACT(EPOCH FROM expires_at)::bigint::text";
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(challenge_id),
      db::PgParam::text(challenge_kind_to_string(kind)),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "challenge invalid, expired, or already used"));
  }
  return decode_challenge_row(*res);
}

auto create_oidc_state(db::PgTransaction& tx, std::string_view state_plain,
                       const OidcStateRecord& record, std::int64_t ttl_seconds,
                       std::optional<std::string_view> client_ip) -> Result<void> {
  if (state_plain.empty() || record.provider_id.empty() || record.redirect_uri.empty() ||
      record.nonce.empty() || record.pkce_verifier.empty() || ttl_seconds <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid OIDC state input"));
  }
  const auto state_hash = sha256_bytes(state_plain);
  constexpr std::string_view sql =
      "INSERT INTO oidc_auth_states (state_hash, provider_id, redirect_uri, return_to, nonce,"
      "  pkce_verifier, client_ip, expires_at)"
      " VALUES ($1::bytea, $2, $3, $4, $5, $6, $7::inet,"
      "  now() + make_interval(secs => $8::double precision))";
  const db::PgParam ip_param =
      (client_ip && !client_ip->empty()) ? db::PgParam::text(*client_ip) : db::PgParam::null();
  const std::array<db::PgParam, 8> params{
      db::PgParam::binary(as_byte_span(state_hash)),
      db::PgParam::text(record.provider_id),
      db::PgParam::text(record.redirect_uri),
      db::PgParam::text(record.return_to),
      db::PgParam::text(record.nonce),
      db::PgParam::text(record.pkce_verifier),
      ip_param,
      db::PgParam::int64(ttl_seconds),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return {};
}

auto consume_oidc_state(db::PgTransaction& tx, std::string_view state_plain)
    -> Result<OidcStateRecord> {
  if (state_plain.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "OIDC state is empty"));
  }
  const auto state_hash = sha256_bytes(state_plain);
  constexpr std::string_view sql =
      "UPDATE oidc_auth_states SET consumed_at = now()"
      " WHERE state_hash = $1::bytea AND consumed_at IS NULL AND expires_at > now()"
      " RETURNING provider_id, redirect_uri, return_to, nonce, pkce_verifier";
  const std::array<db::PgParam, 1> params{db::PgParam::binary(as_byte_span(state_hash))};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC state invalid, expired, or already used"));
  }
  return OidcStateRecord{std::string(res->text(0, 0)), std::string(res->text(0, 1)),
                         std::string(res->text(0, 2)), std::string(res->text(0, 3)),
                         std::string(res->text(0, 4))};
}

auto prune_expired_auth_rows(db::PgTransaction& tx) -> Result<PrunedAuthRows> {
  PrunedAuthRows removed;
  constexpr std::string_view delete_challenges =
      "DELETE FROM auth_challenges WHERE expires_at < now() - interval '1 hour'";
  auto challenges = tx.exec_params(delete_challenges, {});
  if (!challenges) {
    return std::unexpected(challenges.error());
  }
  removed.challenges = challenges->affected_rows();
  constexpr std::string_view delete_states =
      "DELETE FROM oidc_auth_states WHERE expires_at < now() - interval '1 hour'";
  auto states = tx.exec_params(delete_states, {});
  if (!states) {
    return std::unexpected(states.error());
  }
  removed.oidc_states = states->affected_rows();
  return removed;
}

}  // namespace cms::auth
