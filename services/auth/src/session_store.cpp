#include <cms/auth/session_store.hpp>

#include <cms/auth/actor_kind.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <sodium.h>

#include <cms/db/outbox_store.hpp>

namespace cms::auth {
namespace {

constexpr int BASE64_VARIANT = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

template <typename T>
auto as_bytes(std::span<const T> input) -> std::span<const std::byte> {
  return std::as_bytes(input);
}

auto sha256_string(std::string_view text) -> std::array<std::uint8_t, SESSION_HASH_BYTES> {
  std::array<std::uint8_t, SESSION_HASH_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  return digest;
}

auto random_b64url_token(std::size_t num_bytes) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::vector<std::uint8_t> raw(num_bytes);
  randombytes_buf(raw.data(), raw.size());
  const auto max_len = sodium_base64_encoded_len(raw.size(), BASE64_VARIANT);
  std::string out(max_len, '\0');
  const auto* written =
      sodium_bin2base64(out.data(), out.size(), raw.data(), raw.size(), BASE64_VARIANT);
  sodium_memzero(raw.data(), raw.size());
  if (written == nullptr) {
    return std::unexpected(Error::make(ErrorCode::internal, "base64url token encoding failed"));
  }
  out.resize(std::string_view{written}.size());
  return out;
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

auto ascii_lowercase(std::string_view text) -> std::string {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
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

auto parse_pg_text_array(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (text.size() < 2 || text.front() != '{' || text.back() != '}') {
    return out;
  }
  const std::string_view inner = text.substr(1, text.size() - 2);
  if (inner.empty()) {
    return out;
  }
  std::size_t pos = 0;
  while (pos < inner.size()) {
    std::string item;
    if (inner[pos] == '"') {
      ++pos;
      while (pos < inner.size()) {
        const char ch = inner[pos++];
        if (ch == '\\' && pos < inner.size()) {
          item.push_back(inner[pos++]);
        } else if (ch == '"') {
          break;
        } else {
          item.push_back(ch);
        }
      }
      if (pos < inner.size() && inner[pos] == ',') {
        ++pos;
      }
    } else {
      const auto comma = inner.find(',', pos);
      if (comma == std::string_view::npos) {
        item.assign(inner.substr(pos));
        pos = inner.size();
      } else {
        item.assign(inner.substr(pos, comma - pos));
        pos = comma + 1;
      }
    }
    if (!item.empty()) {
      out.push_back(std::move(item));
    }
  }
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

auto encode_session_theft_event_proto(std::string_view principal_id, std::string_view family_id,
                                      std::int64_t detected_at_epoch) -> std::vector<std::byte> {
  std::vector<std::byte> payload;
  pb_append_string(payload, 1U, principal_id);
  pb_append_string(payload, 2U, family_id);
  std::vector<std::byte> ts_msg;
  if (detected_at_epoch != 0) {
    pb_append_tag(ts_msg, 1U, 0U);
    pb_append_varint(ts_msg, static_cast<std::uint64_t>(detected_at_epoch));
  }
  pb_append_bytes(payload, 3U, ts_msg);
  return payload;
}

auto handle_reuse_theft(db::PgTransaction& tx, std::string_view principal_id,
                        std::string_view family_id, std::int64_t now_epoch,
                        std::string_view request_id, std::string_view traceparent) -> Result<void> {
  constexpr std::string_view revoke_sql =
      "UPDATE browser_sessions"
      " SET revoked_at = now(), revocation_reason = 'reuse_detected'"
      " WHERE family_id = $1::uuid AND revoked_at IS NULL";
  const std::array<db::PgParam, 1> params{db::PgParam::text(family_id)};
  auto rev = tx.exec_params(revoke_sql, params);
  if (!rev) {
    return std::unexpected(rev.error());
  }

  db::OutboxRecord record;
  record.aggregate_type = "session_family";
  record.aggregate_id = std::string(family_id);
  record.subject = std::string(SESSION_THEFT_EVENT_SUBJECT);
  record.payload_proto_type = std::string(SESSION_THEFT_PROTO_TYPE);
  record.payload_bytes = encode_session_theft_event_proto(principal_id, family_id, now_epoch);
  record.request_id = std::string(request_id);
  record.traceparent = std::string(traceparent);
  auto enqueued = db::OutboxStore::enqueue(tx, record);
  if (!enqueued) {
    return std::unexpected(enqueued.error());
  }
  return {};
}

}  // namespace

auto SessionConfig::validate() const -> Result<void> {
  std::vector<std::string> problems;
  if (session_ttl_seconds <= 0) {
    problems.emplace_back("session_ttl_seconds must be positive");
  }
  if (silent_rotation_seconds < MIN_SILENT_ROTATION_SECONDS ||
      silent_rotation_seconds > MAX_SILENT_ROTATION_SECONDS) {
    problems.emplace_back("silent_rotation_seconds must be in [900, 1800]");
  }
  if (grace_window_seconds < 0 || grace_window_seconds > 60) {
    problems.emplace_back("grace_window_seconds must be in [0, 60]");
  }
  if (step_up_ttl_seconds < MIN_STEP_UP_TTL_SECONDS ||
      step_up_ttl_seconds > MAX_STEP_UP_TTL_SECONDS) {
    problems.emplace_back("step_up_ttl_seconds must be in [600, 900]");
  }
  if (!problems.empty()) {
    std::ostringstream out;
    out << "invalid SessionConfig: ";
    for (std::size_t i = 0; i < problems.size(); ++i) {
      if (i > 0) {
        out << "; ";
      }
      out << problems[i];
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, out.str()));
  }
  return {};
}

auto format_session_cookie(std::string_view opaque_session_token, std::int64_t max_age_seconds)
    -> Result<std::string> {
  if (opaque_session_token.empty() || max_age_seconds < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid session cookie token or max_age"));
  }
  for (const char ch : opaque_session_token) {
    const auto uch = static_cast<unsigned char>(ch);
    if (ch == ';' || ch == ',' || std::isspace(uch) != 0 || uch < 0x21U || uch >= 0x7FU) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "session token contains illegal cookie chars"));
    }
  }
  return std::string(SESSION_COOKIE_NAME) + "=" + std::string(opaque_session_token) +
         "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=" + std::to_string(max_age_seconds);
}

auto format_clear_session_cookie() -> std::string {
  return std::string(SESSION_COOKIE_NAME) +
         "=; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=0";
}

auto verify_csrf(const CsrfCheckInput& input) -> Result<void> {
  if (!input.is_state_changing) {
    return {};
  }
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }

  if (!input.sec_fetch_site.empty()) {
    const std::string fetch_site = ascii_lowercase(input.sec_fetch_site);
    if (fetch_site != "same-origin") {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "CSRF rejected by Sec-Fetch-Site"));
    }
    if (!input.origin.empty() &&
        (input.expected_origin.empty() || input.origin != input.expected_origin)) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "CSRF rejected by Origin mismatch"));
    }
  } else {
    if (input.expected_origin.empty() || input.origin.empty() ||
        input.origin != input.expected_origin) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "CSRF rejected by Origin fallback"));
    }
  }

  if (input.provided_csrf_token.empty() ||
      input.expected_csrf_token_hash.size() != SESSION_HASH_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "CSRF synchronizer token missing"));
  }
  const auto candidate_hash = sha256_string(input.provided_csrf_token);
  if (sodium_memcmp(candidate_hash.data(), input.expected_csrf_token_hash.data(),
                    SESSION_HASH_BYTES) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "CSRF synchronizer token mismatch"));
  }
  return {};
}

auto create_session(db::PgTransaction& tx, std::string_view principal_id,
                    std::string_view user_agent, std::optional<std::string_view> client_ip,
                    const SessionConfig& config) -> Result<IssuedSession> {
  if (auto valid = config.validate(); !valid) {
    return std::unexpected(valid.error());
  }
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }

  constexpr std::string_view principal_sql =
      "SELECT kind, status, capabilities::text FROM principals WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> p_params{db::PgParam::text(principal_id)};
  auto p_res = tx.exec_params(principal_sql, p_params);
  if (!p_res) {
    return std::unexpected(p_res.error());
  }
  if (p_res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "principal not found"));
  }
  if (p_res->text(0, 1) != "active") {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "principal is not active"));
  }
  const auto actor_kind = actor_kind_for_principal(p_res->text(0, 0));
  if (actor_kind == authz::ActorKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::internal, "unknown principals.kind value"));
  }
  const auto cap_names = parse_pg_text_array(p_res->text(0, 2));
  auto caps = authz::parse_capability_mask(cap_names);
  if (!caps) {
    return std::unexpected(caps.error());
  }

  auto session_id = generate_uuid_v7();
  auto family_id = generate_uuid_v7();
  auto opaque_token = random_b64url_token(SESSION_TOKEN_BYTES);
  auto csrf_token = random_b64url_token(SESSION_TOKEN_BYTES);
  if (!session_id || !family_id || !opaque_token || !csrf_token) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "session token generation failed"));
  }
  const auto token_hash = sha256_string(*opaque_token);
  const auto csrf_hash = sha256_string(*csrf_token);

  constexpr std::string_view ins_sql =
      "INSERT INTO browser_sessions ("
      "  id, principal_id, family_id, token_hash, csrf_token_hash,"
      "  user_agent, client_ip, expires_at"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3::uuid, $4::bytea, $5::bytea,"
      "  $6, $7::inet, now() + make_interval(secs => $8::double precision)"
      ") RETURNING EXTRACT(EPOCH FROM expires_at)::bigint::text";
  const db::PgParam ip_param =
      (client_ip && !client_ip->empty()) ? db::PgParam::text(*client_ip) : db::PgParam::null();
  const std::array<db::PgParam, 8> params{
      db::PgParam::text(*session_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(*family_id),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(csrf_hash))),
      db::PgParam::text(user_agent),
      ip_param,
      db::PgParam::int64(config.session_ttl_seconds),
  };
  auto ins_res = tx.exec_params(ins_sql, params);
  if (!ins_res) {
    return std::unexpected(ins_res.error());
  }
  auto expires_epoch = parse_int64_field(ins_res->text(0, 0));
  if (!expires_epoch) {
    return std::unexpected(expires_epoch.error());
  }

  SessionContext ctx;
  ctx.session_id = *session_id;
  ctx.family_id = *family_id;
  ctx.principal_id = std::string(principal_id);
  ctx.actor_kind = actor_kind;
  ctx.effective_caps = *caps;
  ctx.expires_at_epoch = *expires_epoch;
  ctx.rotation_recommended = false;
  ctx.theft_detected = false;
  return IssuedSession{std::move(*opaque_token), std::move(*csrf_token), std::move(ctx)};
}

auto verify_session(db::PgTransaction& tx, std::string_view opaque_session_token,
                    const CsrfCheckInput& csrf_input, const SessionConfig& config,
                    std::string_view request_id, std::string_view traceparent)
    -> Result<VerifySessionResult> {
  if (auto valid = config.validate(); !valid) {
    return std::unexpected(valid.error());
  }
  VerifySessionResult outcome;
  if (opaque_session_token.empty()) {
    outcome.failure_reason = "missing_session_token";
    return outcome;
  }
  const auto token_hash = sha256_string(opaque_session_token);
  constexpr std::string_view sql =
      "SELECT s.id::text, s.principal_id::text, s.family_id::text, s.csrf_token_hash,"
      "       EXTRACT(EPOCH FROM s.created_at)::bigint::text,"
      "       EXTRACT(EPOCH FROM s.expires_at)::bigint::text,"
      "       EXTRACT(EPOCH FROM s.step_up_expires_at)::bigint::text,"
      "       (s.rotated_at IS NOT NULL)::text,"
      "       (s.grace_until IS NOT NULL AND now() <= s.grace_until)::text,"
      "       (s.revoked_at IS NOT NULL)::text,"
      "       (s.expires_at <= now())::text,"
      "       EXTRACT(EPOCH FROM now())::bigint::text,"
      "       p.kind, p.status, p.capabilities::text"
      " FROM browser_sessions s"
      " JOIN principals p ON p.id = s.principal_id"
      " WHERE s.token_hash = $1::bytea";
  const std::array<db::PgParam, 1> params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    outcome.failure_reason = "session_not_found";
    return outcome;
  }

  const bool is_revoked = (res->text(0, 9) == "t" || res->text(0, 9) == "true");
  const bool is_expired = (res->text(0, 10) == "t" || res->text(0, 10) == "true");
  const bool is_rotated = (res->text(0, 7) == "t" || res->text(0, 7) == "true");
  const bool in_grace = (res->text(0, 8) == "t" || res->text(0, 8) == "true");
  const std::string session_id(res->text(0, 0));
  const std::string principal_id(res->text(0, 1));
  const std::string family_id(res->text(0, 2));
  auto created_epoch = parse_int64_field(res->text(0, 4));
  auto expires_epoch = parse_int64_field(res->text(0, 5));
  auto now_epoch = parse_int64_field(res->text(0, 11));
  if (!created_epoch || !expires_epoch || !now_epoch) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid session timestamps"));
  }

  if (is_revoked) {
    outcome.failure_reason = "session_revoked";
    return outcome;
  }
  if (is_expired) {
    outcome.failure_reason = "session_expired";
    return outcome;
  }
  if (res->text(0, 13) != "active") {
    outcome.failure_reason = "principal_inactive";
    return outcome;
  }

  if (is_rotated && !in_grace) {
    constexpr std::string_view lock_theft_sql =
        "SELECT 1 FROM browser_sessions WHERE family_id = $1::uuid FOR UPDATE";
    auto locked = tx.exec_params(lock_theft_sql,
                                 std::array<db::PgParam, 1>{db::PgParam::text(family_id)});
    if (!locked) {
      return std::unexpected(locked.error());
    }
    auto theft_res =
        handle_reuse_theft(tx, principal_id, family_id, *now_epoch, request_id, traceparent);
    if (!theft_res) {
      return std::unexpected(theft_res.error());
    }
    outcome.valid = false;
    outcome.theft_detected = true;
    outcome.failure_reason = "session_reuse_detected";
    outcome.session.session_id = session_id;
    outcome.session.family_id = family_id;
    outcome.session.principal_id = principal_id;
    outcome.session.theft_detected = true;
    return outcome;
  }

  auto stored_csrf_hash = res->bytea(0, 3);
  if (!stored_csrf_hash || stored_csrf_hash->size() != SESSION_HASH_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt csrf_token_hash in DB"));
  }
  std::array<std::uint8_t, SESSION_HASH_BYTES> csrf_hash_bytes{};
  for (std::size_t i = 0; i < SESSION_HASH_BYTES; ++i) {
    csrf_hash_bytes[i] = static_cast<std::uint8_t>((*stored_csrf_hash)[i]);
  }
  CsrfCheckInput check_input = csrf_input;
  check_input.expected_csrf_token_hash = csrf_hash_bytes;
  auto csrf_res = verify_csrf(check_input);
  sodium_memzero(csrf_hash_bytes.data(), csrf_hash_bytes.size());
  if (!csrf_res) {
    outcome.failure_reason = "csrf_failed";
    return outcome;
  }

  const auto actor_kind = actor_kind_for_principal(res->text(0, 12));
  if (actor_kind == authz::ActorKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::internal, "unknown principals.kind value"));
  }
  const auto cap_names = parse_pg_text_array(res->text(0, 14));
  auto caps = authz::parse_capability_mask(cap_names);
  if (!caps) {
    return std::unexpected(caps.error());
  }

  outcome.valid = true;
  outcome.grace_window_hit = is_rotated && in_grace;
  outcome.session.session_id = session_id;
  outcome.session.family_id = family_id;
  outcome.session.principal_id = principal_id;
  outcome.session.actor_kind = actor_kind;
  outcome.session.effective_caps = *caps;
  outcome.session.expires_at_epoch = *expires_epoch;
  if (!res->is_null(0, 6)) {
    auto step_up = parse_int64_field(res->text(0, 6));
    if (step_up && *step_up > *now_epoch) {
      outcome.session.step_up_expires_at_epoch = *step_up;
    }
  }
  outcome.session.rotation_recommended =
      outcome.grace_window_hit || ((*now_epoch - *created_epoch) >= config.silent_rotation_seconds);
  outcome.session.theft_detected = false;
  return outcome;
}

auto rotate_session(db::PgTransaction& tx, std::string_view opaque_session_token,
                    bool privilege_change, std::string_view user_agent,
                    std::optional<std::string_view> client_ip, const SessionConfig& config,
                    std::string_view request_id, std::string_view traceparent)
    -> Result<RotateSessionResult> {
  if (auto valid = config.validate(); !valid) {
    return std::unexpected(valid.error());
  }
  if (opaque_session_token.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "missing opaque session token"));
  }
  const auto token_hash = sha256_string(opaque_session_token);
  constexpr std::string_view lock_sql =
      "SELECT s.id::text, s.principal_id::text, s.family_id::text,"
      "       EXTRACT(EPOCH FROM s.expires_at)::bigint::text,"
      "       EXTRACT(EPOCH FROM s.step_up_expires_at)::bigint::text,"
      "       (s.rotated_at IS NOT NULL)::text,"
      "       (s.grace_until IS NOT NULL AND now() <= s.grace_until)::text,"
      "       (s.revoked_at IS NOT NULL)::text,"
      "       (s.expires_at <= now())::text,"
      "       EXTRACT(EPOCH FROM now())::bigint::text,"
      "       p.kind, p.status, p.capabilities::text"
      " FROM browser_sessions s"
      " JOIN principals p ON p.id = s.principal_id"
      " WHERE s.token_hash = $1::bytea"
      " FOR UPDATE OF s";
  const std::array<db::PgParam, 1> lock_params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
  };
  auto res = tx.exec_params(lock_sql, lock_params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "session not found"));
  }

  const std::string old_id(res->text(0, 0));
  const std::string principal_id(res->text(0, 1));
  const std::string family_id(res->text(0, 2));
  const bool is_revoked = (res->text(0, 7) == "t" || res->text(0, 7) == "true");
  const bool is_expired = (res->text(0, 8) == "t" || res->text(0, 8) == "true");
  const bool is_rotated = (res->text(0, 5) == "t" || res->text(0, 5) == "true");
  const bool in_grace = (res->text(0, 6) == "t" || res->text(0, 6) == "true");
  auto expires_epoch = parse_int64_field(res->text(0, 3));
  auto now_epoch = parse_int64_field(res->text(0, 9));
  if (!expires_epoch || !now_epoch) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid session timestamps"));
  }
  if (is_revoked || is_expired || res->text(0, 11) != "active") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "session is no longer active"));
  }

  const auto actor_kind = actor_kind_for_principal(res->text(0, 10));
  if (actor_kind == authz::ActorKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::internal, "unknown principals.kind value"));
  }
  const auto cap_names = parse_pg_text_array(res->text(0, 12));
  auto caps = authz::parse_capability_mask(cap_names);
  if (!caps) {
    return std::unexpected(caps.error());
  }

  if (is_rotated) {
    RotateSessionResult out;
    out.session.session_id = old_id;
    out.session.family_id = family_id;
    out.session.principal_id = principal_id;
    out.session.actor_kind = actor_kind;
    out.session.effective_caps = *caps;
    out.session.expires_at_epoch = *expires_epoch;
    if (in_grace) {
      out.grace_window_hit = true;
      out.session.rotation_recommended = true;
      return out;
    }
    auto theft_res =
        handle_reuse_theft(tx, principal_id, family_id, *now_epoch, request_id, traceparent);
    if (!theft_res) {
      return std::unexpected(theft_res.error());
    }
    out.theft_detected = true;
    out.session.theft_detected = true;
    return out;
  }

  constexpr std::string_view mark_sql =
      "UPDATE browser_sessions"
      " SET rotated_at = now(),"
      "     grace_until = now() + make_interval(secs => $2::double precision)"
      " WHERE id = $1::uuid AND rotated_at IS NULL AND revoked_at IS NULL"
      " RETURNING id::text";
  const std::array<db::PgParam, 2> mark_params{
      db::PgParam::text(old_id),
      db::PgParam::int64(config.grace_window_seconds),
  };
  auto mark_res = tx.exec_params(mark_sql, mark_params);
  if (!mark_res) {
    return std::unexpected(mark_res.error());
  }
  if (mark_res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::conflict, "concurrent session rotation race"));
  }

  auto new_id = generate_uuid_v7();
  auto new_token = random_b64url_token(SESSION_TOKEN_BYTES);
  auto new_csrf = random_b64url_token(SESSION_TOKEN_BYTES);
  if (!new_id || !new_token || !new_csrf) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "session token generation failed"));
  }
  const auto new_token_hash = sha256_string(*new_token);
  const auto new_csrf_hash = sha256_string(*new_csrf);

  std::optional<std::int64_t> inherited_step_up;
  if (!privilege_change && !res->is_null(0, 4)) {
    auto step_up = parse_int64_field(res->text(0, 4));
    if (step_up && *step_up > *now_epoch) {
      inherited_step_up = *step_up;
    }
  }

  constexpr std::string_view ins_sql =
      "INSERT INTO browser_sessions ("
      "  id, principal_id, family_id, token_hash, csrf_token_hash,"
      "  parent_session_id, user_agent, client_ip, expires_at, step_up_expires_at"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3::uuid, $4::bytea, $5::bytea,"
      "  $6::uuid, $7, $8::inet,"
      "  now() + make_interval(secs => $9::double precision),"
      "  CASE WHEN $10::bigint IS NULL THEN NULL ELSE to_timestamp($10::double precision) END"
      ") RETURNING EXTRACT(EPOCH FROM expires_at)::bigint::text";
  const db::PgParam ip_param =
      (client_ip && !client_ip->empty()) ? db::PgParam::text(*client_ip) : db::PgParam::null();
  const db::PgParam step_up_param =
      inherited_step_up ? db::PgParam::int64(*inherited_step_up) : db::PgParam::null();
  const std::array<db::PgParam, 10> ins_params{
      db::PgParam::text(*new_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(family_id),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(new_token_hash))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(new_csrf_hash))),
      db::PgParam::text(old_id),
      db::PgParam::text(user_agent),
      ip_param,
      db::PgParam::int64(config.session_ttl_seconds),
      step_up_param,
  };
  auto ins_res = tx.exec_params(ins_sql, ins_params);
  if (!ins_res) {
    return std::unexpected(ins_res.error());
  }
  auto new_expires = parse_int64_field(ins_res->text(0, 0));
  if (!new_expires) {
    return std::unexpected(new_expires.error());
  }

  RotateSessionResult out;
  out.opaque_session_token = std::move(*new_token);
  out.csrf_token = std::move(*new_csrf);
  out.session.session_id = *new_id;
  out.session.family_id = family_id;
  out.session.principal_id = principal_id;
  out.session.actor_kind = actor_kind;
  out.session.effective_caps = *caps;
  out.session.expires_at_epoch = *new_expires;
  out.session.step_up_expires_at_epoch = inherited_step_up;
  return out;
}

auto revoke_session(db::PgTransaction& tx, std::string_view session_id, bool revoke_entire_family,
                    std::string_view reason) -> Result<std::int32_t> {
  if (!is_valid_uuid_text(session_id) || reason.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid session_id or revocation reason"));
  }
  if (revoke_entire_family) {
    constexpr std::string_view sql =
        "UPDATE browser_sessions"
        " SET revoked_at = now(), revocation_reason = $2"
        " WHERE family_id = (SELECT family_id FROM browser_sessions WHERE id = $1::uuid)"
        "   AND revoked_at IS NULL";
    const std::array<db::PgParam, 2> params{
        db::PgParam::text(session_id),
        db::PgParam::text(reason),
    };
    auto res = tx.exec_params(sql, params);
    if (!res) {
      return std::unexpected(res.error());
    }
    return static_cast<std::int32_t>(res->affected_rows());
  }

  constexpr std::string_view sql =
      "UPDATE browser_sessions"
      " SET revoked_at = now(), revocation_reason = $2"
      " WHERE id = $1::uuid AND revoked_at IS NULL";
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(session_id),
      db::PgParam::text(reason),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return static_cast<std::int32_t>(res->affected_rows());
}

auto elevate_step_up(db::PgTransaction& tx, std::string_view session_id, std::int64_t ttl_seconds)
    -> Result<std::int64_t> {
  if (!is_valid_uuid_text(session_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid session_id UUID"));
  }
  if (ttl_seconds < MIN_STEP_UP_TTL_SECONDS || ttl_seconds > MAX_STEP_UP_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "step-up ttl_seconds must be in [600, 900]"));
  }
  constexpr std::string_view sql =
      "UPDATE browser_sessions"
      " SET step_up_expires_at = now() + make_interval(secs => $2::double precision)"
      " WHERE id = $1::uuid AND revoked_at IS NULL AND rotated_at IS NULL AND expires_at > now()"
      " RETURNING EXTRACT(EPOCH FROM step_up_expires_at)::bigint::text";
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(session_id),
      db::PgParam::int64(ttl_seconds),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "active unrotated session not found for step-up"));
  }
  return parse_int64_field(res->text(0, 0));
}

auto elevate_step_up_rotated(db::PgTransaction& tx, std::string_view session_id,
                             std::int64_t ttl_seconds, std::string_view user_agent,
                             std::optional<std::string_view> client_ip)
    -> Result<ElevateStepUpResult> {
  if (!is_valid_uuid_text(session_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid session_id UUID"));
  }
  if (ttl_seconds < MIN_STEP_UP_TTL_SECONDS || ttl_seconds > MAX_STEP_UP_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "step-up ttl_seconds must be in [600, 900]"));
  }
  constexpr std::string_view lock_sql =
      "SELECT s.principal_id::text, s.family_id::text,"
      "       EXTRACT(EPOCH FROM s.expires_at)::bigint::text,"
      "       (s.revoked_at IS NOT NULL OR s.rotated_at IS NOT NULL)::text,"
      "       (s.expires_at <= now())::text,"
      "       p.kind, p.status, p.capabilities::text"
      " FROM browser_sessions s"
      " JOIN principals p ON p.id = s.principal_id"
      " WHERE s.id = $1::uuid"
      " FOR UPDATE OF s";
  const std::array<db::PgParam, 1> lock_params{db::PgParam::text(session_id)};
  auto locked = tx.exec_params(lock_sql, lock_params);
  if (!locked) {
    return std::unexpected(locked.error());
  }
  if (locked->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "active unrotated session not found for step-up"));
  }
  const bool unavailable = (locked->text(0, 3) == "t" || locked->text(0, 3) == "true") ||
                           (locked->text(0, 4) == "t" || locked->text(0, 4) == "true") ||
                           locked->text(0, 6) != "active";
  if (unavailable) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "session is no longer active"));
  }
  const auto actor_kind = actor_kind_for_principal(locked->text(0, 5));
  const auto cap_names = parse_pg_text_array(locked->text(0, 7));
  auto caps = authz::parse_capability_mask(cap_names);
  auto expires_epoch = parse_int64_field(locked->text(0, 2));
  if (actor_kind == authz::ActorKind::unspecified || !caps || !expires_epoch) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt session or principal row"));
  }
  auto new_token = random_b64url_token(SESSION_TOKEN_BYTES);
  auto new_csrf = random_b64url_token(SESSION_TOKEN_BYTES);
  if (!new_token || !new_csrf) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "session token generation failed"));
  }
  const auto token_hash = sha256_string(*new_token);
  const auto csrf_hash = sha256_string(*new_csrf);
  constexpr std::string_view update_sql =
      "UPDATE browser_sessions"
      " SET token_hash = $2::bytea, csrf_token_hash = $3::bytea,"
      "     user_agent = $4, client_ip = $5::inet,"
      "     step_up_expires_at = now() + make_interval(secs => $6::double precision)"
      " WHERE id = $1::uuid AND revoked_at IS NULL AND rotated_at IS NULL AND expires_at > now()"
      " RETURNING EXTRACT(EPOCH FROM step_up_expires_at)::bigint::text";
  const db::PgParam ip_param =
      (client_ip && !client_ip->empty()) ? db::PgParam::text(*client_ip) : db::PgParam::null();
  const std::array<db::PgParam, 6> params{
      db::PgParam::text(session_id),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(csrf_hash))),
      db::PgParam::text(user_agent),
      ip_param,
      db::PgParam::int64(ttl_seconds),
  };
  auto res = tx.exec_params(update_sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "session is no longer active"));
  }
  auto step_up_epoch = parse_int64_field(res->text(0, 0));
  if (!step_up_epoch) {
    return std::unexpected(step_up_epoch.error());
  }
  ElevateStepUpResult out;
  out.rotated_session_token = std::move(*new_token);
  out.rotated_csrf_token = std::move(*new_csrf);
  out.session.session_id = std::string(session_id);
  out.session.family_id = std::string(locked->text(0, 1));
  out.session.principal_id = std::string(locked->text(0, 0));
  out.session.actor_kind = actor_kind;
  out.session.effective_caps = *caps;
  out.session.expires_at_epoch = *expires_epoch;
  out.session.step_up_expires_at_epoch = *step_up_epoch;
  return out;
}

}  // namespace cms::auth
