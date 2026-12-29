#include <cms/auth/oidc_paseto.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sodium.h>

#include <cms/auth/api_credentials.hpp>
#include <cms/auth/san.hpp>
#include <cms/db/outbox_store.hpp>

#include "mint_scope.hpp"

namespace cms::auth {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

constexpr std::array<std::string_view, 8> ALLOWED_TARGET_SERVICES{
    "gateway", "auth", "control", "bank", "classroom", "submission", "judge", "generator",
};

auto is_allowed_target_service(std::string_view target_service) noexcept -> bool {
  for (const auto allowed : ALLOWED_TARGET_SERVICES) {
    if (target_service == allowed) {
      return true;
    }
  }
  return false;
}

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

template <typename T>
auto as_bytes(std::span<const T> input) -> std::span<const std::byte> {
  return std::as_bytes(input);
}

auto ascii_lowercase(std::string_view text) -> std::string {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

auto constant_time_equal(std::string_view lhs, std::string_view rhs) noexcept -> bool {
  if (lhs.size() != rhs.size()) {
    return false;
  }
  return sodium_memcmp(lhs.data(), rhs.data(), lhs.size()) == 0;
}

auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(),
                     [](unsigned char ch) { return std::isspace(ch) != 0; });
}

auto is_valid_uuid_text(std::string_view text) noexcept -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') {
        return false;
      }
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                 (ch >= 'A' && ch <= 'F'))) {
      return false;
    }
  }
  return true;
}

auto generate_uuid_v7() -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  std::int64_t ms = 0;
  struct timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    ms = static_cast<std::int64_t>(ts.tv_sec) * 1000LL +
         static_cast<std::int64_t>(ts.tv_nsec / 1000000L);
  }
  const auto u_ms = static_cast<std::uint64_t>(ms);
  raw[0] = static_cast<std::uint8_t>((u_ms >> 40U) & 0xFFU);
  raw[1] = static_cast<std::uint8_t>((u_ms >> 32U) & 0xFFU);
  raw[2] = static_cast<std::uint8_t>((u_ms >> 24U) & 0xFFU);
  raw[3] = static_cast<std::uint8_t>((u_ms >> 16U) & 0xFFU);
  raw[4] = static_cast<std::uint8_t>((u_ms >> 8U) & 0xFFU);
  raw[5] = static_cast<std::uint8_t>(u_ms & 0xFFU);
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x70U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);

  std::string out;
  out.reserve(36);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out.push_back('-');
    }
    out.push_back(HEX_DIGITS[(static_cast<unsigned>(raw[i]) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[raw[i] & 0x0FU]);
  }
  return out;
}

auto parse_int64_field(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to parse integer DB column"));
  }
  return value;
}

struct LiveAssertionBinding {
  std::int64_t step_up_exp{0};
  std::string auth_method;
};

auto validate_session_binding(db::PgTransaction& tx, std::string_view session_id,
                              std::string_view subject_id) -> Result<LiveAssertionBinding> {
  if (!is_valid_uuid_text(session_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid session_id UUID for assertion mint"));
  }
  constexpr std::string_view sql =
      "SELECT s.principal_id::text,"
      "       COALESCE(EXTRACT(EPOCH FROM s.step_up_expires_at)::bigint, 0)::text,"
      "       EXTRACT(EPOCH FROM now())::bigint::text, p.status"
      " FROM browser_sessions s JOIN principals p ON p.id = s.principal_id"
      " WHERE s.id = $1::uuid AND s.revoked_at IS NULL AND s.expires_at > now()"
      "   AND (s.rotated_at IS NULL OR (s.grace_until IS NOT NULL AND now() <= s.grace_until))";
  const std::array<db::PgParam, 1> params{db::PgParam::text(session_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "live session not found for assertion mint"));
  }
  if (res->text(0, 0) != subject_id) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "live session belongs to another principal"));
  }
  if (res->text(0, 3) != "active") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "session principal is not active"));
  }
  auto step_up = parse_int64_field(res->text(0, 1));
  auto now = parse_int64_field(res->text(0, 2));
  if (!step_up || !now) {
    return std::unexpected(step_up.error());
  }
  LiveAssertionBinding binding;
  binding.step_up_exp = *step_up > *now ? *step_up : 0;
  binding.auth_method = "session:" + std::string(session_id);
  return binding;
}

auto validate_credential_binding(db::PgTransaction& tx, std::string_view credential_id,
                                 std::string_view subject_id) -> Result<LiveAssertionBinding> {
  if (!is_valid_uuid_text(credential_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "invalid credential_id UUID for assertion mint"));
  }
  constexpr std::string_view sql =
      "SELECT t.principal_id::text, p.status"
      " FROM personal_access_tokens t JOIN principals p ON p.id = t.principal_id"
      " WHERE t.id = $1::uuid AND t.revoked_at IS NULL AND t.expires_at > now()";
  const std::array<db::PgParam, 1> params{db::PgParam::text(credential_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "live credential not found for assertion mint"));
  }
  if (res->text(0, 0) != subject_id) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "live credential belongs to another principal"));
  }
  if (res->text(0, 1) != "active") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "credential principal is not active"));
  }
  LiveAssertionBinding binding;
  binding.step_up_exp = 0;
  binding.auth_method = "credential:" + std::string(credential_id);
  return binding;
}

auto extract_email_domain(std::string_view email) -> std::optional<std::string> {
  const auto at_pos = email.find('@');
  if (at_pos == std::string_view::npos || at_pos == 0 || at_pos + 1 >= email.size()) {
    return std::nullopt;
  }
  if (email.find('@', at_pos + 1) != std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view domain = email.substr(at_pos + 1);
  if (domain.find('.') == std::string_view::npos || domain.front() == '.' || domain.back() == '.') {
    return std::nullopt;
  }
  for (const char ch : domain) {
    if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
      return std::nullopt;
    }
  }
  return ascii_lowercase(domain);
}

auto format_pg_text_array(std::span<const std::string> values) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.push_back('"');
    for (const char ch : values[i]) {
      if (ch == '"' || ch == '\\') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    out.push_back('"');
  }
  out.push_back('}');
  return out;
}

void pb_append_varint(std::vector<std::byte>& out, std::uint64_t val) {
  while (val >= 0x80U) {
    out.push_back(static_cast<std::byte>((val & 0x7FU) | 0x80U));
    val >>= 7U;
  }
  out.push_back(static_cast<std::byte>(val));
}

void pb_append_tag(std::vector<std::byte>& out, std::uint32_t field_num, std::uint32_t wire_type) {
  pb_append_varint(out, (static_cast<std::uint64_t>(field_num) << 3U) | wire_type);
}

void pb_append_bytes(std::vector<std::byte>& out, std::uint32_t field_num,
                     std::span<const std::byte> data) {
  pb_append_tag(out, field_num, 2U);
  pb_append_varint(out, data.size());
  out.insert(out.end(), data.begin(), data.end());
}

void pb_append_string(std::vector<std::byte>& out, std::uint32_t field_num, std::string_view text) {
  pb_append_bytes(out, field_num, as_bytes(std::span<const char>(text.data(), text.size())));
}

auto encode_account_closed_event_proto(const CloseAccountInput& input,
                                       std::int64_t closed_at_epoch) -> std::vector<std::byte> {
  std::vector<std::byte> payload;
  pb_append_string(payload, 1U, input.principal_id);

  std::vector<std::byte> actor_msg;
  if (input.requested_by_kind != authz::ActorKind::unspecified) {
    pb_append_tag(actor_msg, 1U, 0U);
    pb_append_varint(actor_msg, static_cast<std::uint64_t>(input.requested_by_kind));
  }
  if (!input.requested_by_id.empty()) {
    pb_append_string(actor_msg, 2U, input.requested_by_id);
  }
  if (!actor_msg.empty()) {
    pb_append_bytes(payload, 2U, actor_msg);
  }
  if (!input.reason.empty()) {
    pb_append_string(payload, 3U, input.reason);
  }
  std::vector<std::byte> ts_msg;
  if (closed_at_epoch != 0) {
    pb_append_tag(ts_msg, 1U, 0U);
    pb_append_varint(ts_msg, static_cast<std::uint64_t>(closed_at_epoch));
  }
  pb_append_bytes(payload, 4U, ts_msg);
  return payload;
}

}  // namespace

auto is_allowed_assertion_caller(std::string_view caller_peer_san) noexcept -> bool {
  for (const auto allowed : ALLOWED_ASSERTION_CALLERS) {
    if (caller_peer_san == allowed) {
      return true;
    }
  }
  return false;
}

auto validate_oidc_callback(const OidcProviderConfig& config, std::string_view expected_state,
                            std::string_view callback_state, std::string_view expected_nonce,
                            const OidcIdTokenClaims& claims, std::int64_t now_epoch_seconds)
    -> Result<void> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (config.provider_id.empty() || config.issuer.empty() || config.client_id.empty() ||
      config.allowed_domains.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "incomplete OIDC provider configuration"));
  }
  if (expected_state.empty() || callback_state.empty() ||
      !constant_time_equal(expected_state, callback_state)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC state mismatch"));
  }
  if (expected_nonce.empty() || claims.nonce.empty() ||
      !constant_time_equal(expected_nonce, claims.nonce)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC nonce mismatch"));
  }
  if (claims.iss != config.issuer || claims.aud != config.client_id || claims.sub.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC ID token iss/aud/sub mismatch"));
  }
  if (claims.exp <= claims.iat || claims.exp <= now_epoch_seconds - crypto::MAX_CLOCK_SKEW_SECONDS ||
      claims.iat > now_epoch_seconds + 60) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC ID token expired or invalid timestamps"));
  }
  if (!claims.email_verified) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC email_verified must be true"));
  }
  const auto email_domain = extract_email_domain(claims.email);
  if (!email_domain) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC email address malformed"));
  }
  bool domain_allowed = false;
  for (const auto& allowed : config.allowed_domains) {
    if (!allowed.empty() && ascii_lowercase(allowed) == *email_domain) {
      domain_allowed = true;
      break;
    }
  }
  if (!domain_allowed) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "OIDC email domain not in allowed_domains"));
  }
  return {};
}

auto resolve_or_link_oidc_identity(db::PgTransaction& tx, const OidcProviderConfig& config,
                                   std::string_view expected_state, std::string_view callback_state,
                                   std::string_view expected_nonce, const OidcIdTokenClaims& claims,
                                   std::int64_t now_epoch_seconds,
                                   std::span<const std::string> default_learner_caps)
    -> Result<OidcLinkResult> {
  if (auto valid = validate_oidc_callback(config, expected_state, callback_state, expected_nonce,
                                          claims, now_epoch_seconds);
      !valid) {
    return std::unexpected(valid.error());
  }
  if (!default_learner_caps.empty()) {
    auto mask_check = authz::parse_capability_mask(default_learner_caps);
    if (!mask_check) {
      return std::unexpected(mask_check.error());
    }
  }

  constexpr std::string_view lookup_sql =
      "SELECT oi.principal_id::text, p.status"
      " FROM oidc_identities oi"
      " JOIN principals p ON p.id = oi.principal_id"
      " WHERE oi.provider_id = $1 AND oi.subject = $2";
  const std::array<db::PgParam, 2> lookup_params{
      db::PgParam::text(config.provider_id),
      db::PgParam::text(claims.sub),
  };
  auto existing = tx.exec_params(lookup_sql, lookup_params);
  if (!existing) {
    return std::unexpected(existing.error());
  }
  if (existing->row_count() == 1) {
    if (existing->text(0, 1) != "active") {
      return std::unexpected(Error::make(ErrorCode::permission_denied, "principal is not active"));
    }
    return OidcLinkResult{std::string(existing->text(0, 0)), false, false};
  }

  constexpr std::string_view email_sql =
      "SELECT id::text, status, kind FROM principals WHERE lower(email) = lower($1) AND status <> 'closed'";
  const std::array<db::PgParam, 1> email_params{db::PgParam::text(claims.email)};
  auto by_email = tx.exec_params(email_sql, email_params);
  if (!by_email) {
    return std::unexpected(by_email.error());
  }

  std::string principal_id;
  bool newly_provisioned = false;
  if (by_email->row_count() == 1) {
    if (by_email->text(0, 1) != "active") {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "existing principal is not active"));
    }
    if (by_email->text(0, 2) != "learner") {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied, "OIDC email auto-link is restricted to learner accounts"));
    }
    principal_id = std::string(by_email->text(0, 0));
  } else {
    auto new_principal_id = generate_uuid_v7();
    if (!new_principal_id) {
      return std::unexpected(new_principal_id.error());
    }
    const std::string display_name =
        (!claims.display_name.empty() && !is_blank(claims.display_name)) ? claims.display_name
                                                                         : claims.email;
    constexpr std::string_view create_principal_sql =
        "INSERT INTO principals (id, kind, email, display_name, status, capabilities)"
        " VALUES ($1::uuid, 'learner', $2, $3, 'active', $4::text[])";
    const std::array<db::PgParam, 4> create_params{
        db::PgParam::text(*new_principal_id),
        db::PgParam::text(claims.email),
        db::PgParam::text(display_name),
        db::PgParam::text(format_pg_text_array(default_learner_caps)),
    };
    auto create_res = tx.exec_params(create_principal_sql, create_params);
    if (!create_res) {
      return std::unexpected(create_res.error());
    }
    principal_id = std::move(*new_principal_id);
    newly_provisioned = true;
  }

  auto link_id = generate_uuid_v7();
  if (!link_id) {
    return std::unexpected(link_id.error());
  }
  constexpr std::string_view link_sql =
      "INSERT INTO oidc_identities (id, principal_id, provider_id, subject, email_verified)"
      " VALUES ($1::uuid, $2::uuid, $3, $4, true)";
  const std::array<db::PgParam, 4> link_params{
      db::PgParam::text(*link_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(config.provider_id),
      db::PgParam::text(claims.sub),
  };
  auto link_res = tx.exec_params(link_sql, link_params);
  if (!link_res) {
    return std::unexpected(link_res.error());
  }
  return OidcLinkResult{std::move(principal_id), true, newly_provisioned};
}

namespace {

auto mint_service_assertion(const crypto::Ed25519Keypair& keypair, std::string_view kid,
                            const MintServiceAssertionInput& input) -> Result<MintedAssertion> {
  if (!is_allowed_assertion_caller(input.caller_peer_san)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "caller mTLS peer SAN is not permitted to mint assertions"));
  }
  if (!is_allowed_target_service(input.target_service)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "target_service is not in allowed service list"));
  }
  if (input.actor_kind == authz::ActorKind::unspecified ||
      input.actor_kind == authz::ActorKind::peer_unix) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "actor_kind is not permitted in network PASETO assertions"));
  }
  if (kid.empty() || input.subject_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "incomplete service assertion mint input"));
  }
  if (input.ttl_seconds < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion ttl_seconds must be non-negative"));
  }
  std::int64_t effective_ttl = input.ttl_seconds == 0 ? DEFAULT_ASSERTION_TTL_SECONDS : input.ttl_seconds;
  if (effective_ttl > crypto::MAX_ASSERTION_TTL_SECONDS) {
    effective_ttl = crypto::MAX_ASSERTION_TTL_SECONDS;
  }
  const std::int64_t now_epoch =
      input.now_epoch_seconds == 0 ? static_cast<std::int64_t>(std::time(nullptr))
                                   : input.now_epoch_seconds;
  const std::string issuer = input.issuer.empty() ? "cms-auth" : input.issuer;
  auto jti = generate_uuid_v7();
  if (!jti) {
    return std::unexpected(jti.error());
  }

  crypto::AssertionClaims claims;
  claims.iss = issuer;
  claims.aud = input.target_service;
  claims.sub = input.subject_id;
  claims.actor_kind = std::string(authz::actor_kind_to_string(input.actor_kind));
  for (const auto& entry : authz::CAPABILITY_TABLE) {
    if (input.caps.has(entry.capability)) {
      claims.caps.emplace_back(entry.name);
    }
  }
  claims.iat = now_epoch;
  claims.exp = now_epoch + effective_ttl;
  claims.jti = *jti;
  claims.peer_san = input.caller_peer_san;
  claims.kid = std::string(kid);
  claims.step_up_exp = input.step_up_exp;
  claims.auth_method = input.auth_method;

  auto token = crypto::mint_assertion(keypair, claims);
  if (!token) {
    return std::unexpected(token.error());
  }
  return MintedAssertion{std::move(*token), claims.exp, claims.kid};
}

}  // namespace

auto mint_service_assertion_from_db(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                    const MintServiceAssertionInput& input)
    -> Result<MintedAssertion> {
  auto target = normalize_assertion_audience(input.target_service);
  if (!target) {
    return std::unexpected(target.error());
  }
  if (auto scope = authorize_assertion_mint(tx, input.caller_peer_san, *target, input.subject_id,
                                            input.actor_kind, input.caps);
      !scope) {
    return std::unexpected(scope.error());
  }
  MintServiceAssertionInput scoped = input;
  scoped.target_service = *target;
  const bool is_human = scoped.actor_kind == authz::ActorKind::learner ||
                        scoped.actor_kind == authz::ActorKind::admin ||
                        scoped.actor_kind == authz::ActorKind::teacher;
  if (is_human) {
    if (!scoped.session_id.empty() && !scoped.credential_id.empty()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "assertion mint accepts only one of session_id or credential_id"));
    }
    if (!scoped.session_id.empty()) {
      auto binding = validate_session_binding(tx, scoped.session_id, scoped.subject_id);
      if (!binding) {
        return std::unexpected(binding.error());
      }
      scoped.step_up_exp = binding->step_up_exp;
      scoped.auth_method = std::move(binding->auth_method);
    } else if (!scoped.credential_id.empty()) {
      auto binding = validate_credential_binding(tx, scoped.credential_id, scoped.subject_id);
      if (!binding) {
        return std::unexpected(binding.error());
      }
      scoped.step_up_exp = binding->step_up_exp;
      scoped.auth_method = std::move(binding->auth_method);
    } else if (scoped.auth_method.empty()) {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied,
          "human subject assertion mint requires a live session_id or credential_id"));
    } else if (!scoped.auth_method.starts_with("credential:") &&
               !scoped.auth_method.starts_with("session:")) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "human assertion auth_method must carry its binding"));
    }
  } else {
    if (scoped.auth_method.empty()) {
      scoped.auth_method = "service";
    }
    scoped.step_up_exp = 0;
  }
  auto signing_key = load_active_signing_key(tx, sealer);
  if (!signing_key) {
    return std::unexpected(signing_key.error());
  }
  return mint_service_assertion(signing_key->keypair, signing_key->kid, scoped);
}

auto close_account(db::PgTransaction& tx, const CloseAccountInput& input)
    -> Result<CloseAccountResult> {
  if (!is_valid_uuid_text(input.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  constexpr std::string_view lock_sql =
      "SELECT status FROM principals WHERE id = $1::uuid FOR UPDATE";
  const std::array<db::PgParam, 1> id_param{db::PgParam::text(input.principal_id)};
  auto lock_res = tx.exec_params(lock_sql, id_param);
  if (!lock_res) {
    return std::unexpected(lock_res.error());
  }
  if (lock_res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "principal not found"));
  }
  if (lock_res->text(0, 0) == "closed") {
    return std::unexpected(Error::make(ErrorCode::conflict, "principal already closed"));
  }

  constexpr std::string_view tombstone_sql =
      "UPDATE principals"
      " SET email = 'closed-' || id::text || '@erased.invalid',"
      "     display_name = 'Closed Account',"
      "     password_hash = NULL,"
      "     capabilities = ARRAY[]::text[],"
      "     status = 'closed',"
      "     closed_at = now(),"
      "     updated_at = now()"
      " WHERE id = $1::uuid AND status <> 'closed'"
      " RETURNING EXTRACT(EPOCH FROM closed_at)::bigint::text";
  auto tomb_res = tx.exec_params(tombstone_sql, id_param);
  if (!tomb_res) {
    return std::unexpected(tomb_res.error());
  }
  auto closed_epoch = parse_int64_field(tomb_res->text(0, 0));
  if (!closed_epoch) {
    return std::unexpected(closed_epoch.error());
  }

  constexpr std::array<std::string_view, 6> delete_queries{
      "DELETE FROM oidc_identities WHERE principal_id = $1::uuid",
      "DELETE FROM webauthn_credentials WHERE principal_id = $1::uuid",
      "DELETE FROM totp_factors WHERE principal_id = $1::uuid",
      "DELETE FROM recovery_codes WHERE principal_id = $1::uuid",
      "DELETE FROM oauth_authorization_codes WHERE principal_id = $1::uuid",
      "DELETE FROM auth_challenges WHERE principal_id = $1::uuid",
  };
  for (const auto sql : delete_queries) {
    auto del_res = tx.exec_params(sql, id_param);
    if (!del_res) {
      return std::unexpected(del_res.error());
    }
  }

  constexpr std::string_view wipe_sessions_sql =
      "UPDATE browser_sessions"
      " SET user_agent = '',"
      "     client_ip = NULL,"
      "     revoked_at = COALESCE(revoked_at, now()),"
      "     revocation_reason = COALESCE(revocation_reason, 'account_closed')"
      " WHERE principal_id = $1::uuid";
  auto s_res = tx.exec_params(wipe_sessions_sql, id_param);
  if (!s_res) {
    return std::unexpected(s_res.error());
  }

  constexpr std::string_view revoke_pats_sql =
      "UPDATE personal_access_tokens SET revoked_at = COALESCE(revoked_at, now())"
      " WHERE principal_id = $1::uuid";
  auto pat_res = tx.exec_params(revoke_pats_sql, id_param);
  if (!pat_res) {
    return std::unexpected(pat_res.error());
  }

  constexpr std::string_view revoke_refresh_sql =
      "UPDATE oauth_refresh_tokens"
      " SET revoked_at = COALESCE(revoked_at, now()),"
      "     revocation_reason = COALESCE(revocation_reason, 'account_closed')"
      " WHERE principal_id = $1::uuid";
  auto ref_res = tx.exec_params(revoke_refresh_sql, id_param);
  if (!ref_res) {
    return std::unexpected(ref_res.error());
  }

  db::OutboxRecord record;
  record.aggregate_type = "principal";
  record.aggregate_id = input.principal_id;
  record.subject = std::string(ACCOUNT_CLOSED_EVENT_SUBJECT);
  record.payload_proto_type = std::string(ACCOUNT_CLOSED_PROTO_TYPE);
  record.payload_bytes = encode_account_closed_event_proto(input, *closed_epoch);
  record.request_id = input.request_id;
  record.traceparent = input.traceparent;
  auto event_id = db::OutboxStore::enqueue(tx, record);
  if (!event_id) {
    return std::unexpected(event_id.error());
  }
  return CloseAccountResult{input.principal_id, *closed_epoch, std::move(*event_id)};
}

}  // namespace cms::auth
