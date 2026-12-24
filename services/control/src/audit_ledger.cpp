#include <cms/control/audit_ledger.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/obs/observability.hpp>

#include "idempotency.hpp"
#include "json_util.hpp"

namespace cms::control {
namespace {

constexpr std::string_view REDACTED_PLACEHOLDER = "[REDACTED]";
constexpr std::int32_t VERIFY_BATCH_SIZE = 1000;
constexpr std::array<std::string_view, 18> EXTRA_FORBIDDEN_SUBSTRING_STEMS{
    "source_code", "email",      "phone",      "ssn",         "national_id", "bearer",
    "private",     "totp",       "recovery_code", "code_verifier", "nonce",  "client_ip",
    "user_agent",  "master_key", "wrapped_dek", "paseto",     "passphrase",  "oauth_code"};
constexpr std::array<std::string_view, 5> BOUNDARY_FORBIDDEN_TOKENS{
    "pat", "otp", "dek", "kek", "jwt"};

[[nodiscard]] auto to_lower_ascii(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

[[nodiscard]] auto has_boundary_token(std::string_view lower_key, std::string_view token) -> bool {
  std::size_t start = 0;
  while (start < lower_key.size()) {
    while (start < lower_key.size() &&
           std::isalnum(static_cast<unsigned char>(lower_key[start])) == 0) {
      ++start;
    }
    std::size_t end = start;
    while (end < lower_key.size() &&
           std::isalnum(static_cast<unsigned char>(lower_key[end])) != 0) {
      ++end;
    }
    if (end > start && lower_key.substr(start, end - start) == token) {
      return true;
    }
    start = end;
  }
  return false;
}

[[nodiscard]] auto is_forbidden_metadata_key(std::string_view key) -> bool {
  if (cms::obs::is_redacted_key(key)) {
    return true;
  }
  const std::string lower = to_lower_ascii(key);
  if (std::any_of(EXTRA_FORBIDDEN_SUBSTRING_STEMS.begin(), EXTRA_FORBIDDEN_SUBSTRING_STEMS.end(),
                  [&lower](std::string_view stem) {
                    return lower.find(stem) != std::string::npos;
                  })) {
    return true;
  }
  return std::any_of(BOUNDARY_FORBIDDEN_TOKENS.begin(), BOUNDARY_FORBIDDEN_TOKENS.end(),
                     [&lower](std::string_view token) {
                       return has_boundary_token(lower, token);
                     });
}

void redact_json_node(detail::JsonValue& node) {
  if (node.is_object()) {
    for (auto& [key, val] : node.as_object_mut()) {
      if (is_forbidden_metadata_key(key)) {
        val.value = std::string{REDACTED_PLACEHOLDER};
      } else {
        redact_json_node(val);
      }
    }
    return;
  }
  if (node.is_array()) {
    for (auto& elem : std::get<detail::JsonArray>(node.value)) {
      redact_json_node(elem);
    }
  }
}

void update_length_prefixed(crypto_hash_sha256_state& state, std::string_view field) {
  const std::uint64_t len = field.size();
  std::array<std::uint8_t, 8> le_len{};
  for (std::size_t i = 0; i < 8; ++i) {
    le_len[i] = static_cast<std::uint8_t>((len >> (i * 8U)) & 0xFFU);
  }
  crypto_hash_sha256_update(&state, le_len.data(), le_len.size());
  if (!field.empty()) {
    crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(field.data()),
                              field.size());
  }
}

[[nodiscard]] auto is_valid_outcome(std::string_view outcome) noexcept -> bool {
  return outcome == "allowed" || outcome == "denied" || outcome == "succeeded" ||
         outcome == "failed";
}

[[nodiscard]] auto parse_int64_exact(std::string_view text) -> Result<std::int64_t> {
  std::int64_t out = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid integer value read from audit table"));
  }
  return out;
}

[[nodiscard]] auto as_byte_span(const std::uint8_t* data, std::size_t size) noexcept
    -> std::span<const std::byte> {
  return std::span<const std::byte>{reinterpret_cast<const std::byte*>(data), size};
}

[[nodiscard]] auto to_hash_array(const std::vector<std::byte>& src)
    -> Result<std::array<std::uint8_t, AUDIT_HASH_BYTES>> {
  if (src.size() != AUDIT_HASH_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "audit hash column does not contain exactly 32 bytes"));
  }
  std::array<std::uint8_t, AUDIT_HASH_BYTES> out{};
  for (std::size_t i = 0; i < AUDIT_HASH_BYTES; ++i) {
    out[i] = static_cast<std::uint8_t>(src[i]);
  }
  return out;
}

[[nodiscard]] auto base64_encode(std::span<const std::uint8_t> bytes) -> std::string {
  const std::size_t max_len = sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_ORIGINAL);
  std::string out(max_len, '\0');
  sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(),
                    sodium_base64_VARIANT_ORIGINAL);
  while (!out.empty() && out.back() == '\0') {
    out.pop_back();
  }
  return out;
}


struct AppendReplayRecord {
  std::int64_t seq{0};
  std::string fingerprint;
};

[[nodiscard]] auto append_request_fingerprint(const AuditEntryFields& fields) -> std::string {
  const std::array<std::string_view, 9> parts{
      fields.source_service, fields.actor_kind, fields.actor_id, fields.action,
      fields.target_kind,  fields.target_id,  fields.outcome, fields.canonical_metadata_json,
      fields.request_id};
  return detail::fingerprint_fields(parts);
}

[[nodiscard]] auto build_append_response_ref(std::int64_t seq, std::string_view fingerprint)
    -> std::string {
  detail::JsonObject obj;
  obj.emplace("fingerprint", detail::JsonValue{std::string{fingerprint}});
  obj.emplace("seq", detail::JsonValue{seq});
  return detail::to_canonical_json(detail::JsonValue{std::move(obj)});
}

[[nodiscard]] auto parse_append_response_ref(std::string_view ref)
    -> Result<AppendReplayRecord> {
  auto parsed = detail::parse_json_strict(ref);
  if (!parsed.has_value() || !parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for AppendAuditEntry"));
  }
  const auto& obj = parsed->as_object();
  const auto seq_it = obj.find("seq");
  const auto fp_it = obj.find("fingerprint");
  if (seq_it == obj.end() || !seq_it->second.is_int() || fp_it == obj.end() ||
      !fp_it->second.is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for AppendAuditEntry"));
  }
  if (seq_it->second.as_int() <= 0) {
    return std::unexpected(Error::make(
        ErrorCode::internal, "invalid audit idempotency sequence reference"));
  }
  const auto& fingerprint = fp_it->second.as_string();
  if (fingerprint.size() != 64) {
    return std::unexpected(Error::make(
        ErrorCode::internal, "corrupt idempotency fingerprint for AppendAuditEntry"));
  }
  return AppendReplayRecord{.seq = seq_it->second.as_int(), .fingerprint = fingerprint};
}

[[nodiscard]] auto load_appended_entry_in_tx(cms::db::PgTransaction& tx, std::int64_t seq)
    -> Result<AppendedAuditEntry> {
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::int64(seq)};
  auto res = tx.exec_params(
      "SELECT seq::text, recorded_at::text, source_service, prev_hash, entry_hash"
      "  FROM audit.audit_log WHERE seq = $1::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "idempotent audit entry no longer exists"));
  }
  auto row_seq = parse_int64_exact(res->text(0, 0));
  if (!row_seq.has_value()) {
    return std::unexpected(row_seq.error());
  }
  auto prev_bytes = res->bytea(0, 3);
  auto entry_bytes = res->bytea(0, 4);
  if (!prev_bytes.has_value() || !entry_bytes.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt audit hash bytes"));
  }
  auto prev_hash = to_hash_array(*prev_bytes);
  auto entry_hash = to_hash_array(*entry_bytes);
  if (!prev_hash.has_value() || !entry_hash.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid audit hash length"));
  }
  return AppendedAuditEntry{
      .seq = *row_seq,
      .recorded_at = std::string{res->text(0, 1)},
      .source_service = std::string{res->text(0, 2)},
      .prev_hash_hex = detail::bytes_to_hex(prev_hash->data(), prev_hash->size()),
      .entry_hash_hex = detail::bytes_to_hex(entry_hash->data(), entry_hash->size()),
  };
}


struct AuditWhere {
  std::string clause;
  std::vector<cms::db::PgParam> params;
};

void append_text_filter(AuditWhere& where, std::string_view column, std::string_view value) {
  if (value.empty()) {
    return;
  }
  where.params.push_back(cms::db::PgParam::text(value));
  where.clause += " AND ";
  where.clause += column;
  where.clause += " = $";
  where.clause += std::to_string(where.params.size());
}

[[nodiscard]] auto build_audit_where(const AuditListFilter& filter, std::optional<std::int64_t> cursor)
    -> AuditWhere {
  AuditWhere where;
  where.clause = " WHERE true";
  if (filter.from_unix_micros.has_value()) {
    where.params.push_back(cms::db::PgParam::int64(*filter.from_unix_micros));
    where.clause += " AND recorded_at >= to_timestamp($" + std::to_string(where.params.size()) +
                    "::bigint / 1000000.0)";
  }
  if (filter.to_unix_micros.has_value()) {
    where.params.push_back(cms::db::PgParam::int64(*filter.to_unix_micros));
    where.clause += " AND recorded_at <= to_timestamp($" + std::to_string(where.params.size()) +
                    "::bigint / 1000000.0)";
  }
  append_text_filter(where, "actor_id", filter.actor_id);
  append_text_filter(where, "action", filter.action);
  append_text_filter(where, "source_service", filter.source_service);
  append_text_filter(where, "outcome", filter.outcome);
  if (cursor.has_value()) {
    where.params.push_back(cms::db::PgParam::int64(*cursor));
    where.clause += " AND seq < $" + std::to_string(where.params.size()) + "::bigint";
  }
  return where;
}

[[nodiscard]] auto parse_listed_entry(const cms::db::PgResult& res, int row)
    -> Result<AuditListedEntry> {
  auto seq = parse_int64_exact(res.text(row, 0));
  if (!seq.has_value()) {
    return std::unexpected(seq.error());
  }
  auto prev_bytes = res.bytea(row, 9);
  auto entry_bytes = res.bytea(row, 10);
  if (!prev_bytes.has_value() || !entry_bytes.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt audit hash bytes"));
  }
  auto prev_hash = to_hash_array(*prev_bytes);
  auto entry_hash = to_hash_array(*entry_bytes);
  if (!prev_hash.has_value() || !entry_hash.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid audit hash length"));
  }
  return AuditListedEntry{
      .seq = *seq,
      .source_service = std::string{res.text(row, 1)},
      .actor_kind = std::string{res.text(row, 2)},
      .actor_id = std::string{res.text(row, 3)},
      .action = std::string{res.text(row, 4)},
      .target_kind = std::string{res.text(row, 5)},
      .target_id = std::string{res.text(row, 6)},
      .outcome = std::string{res.text(row, 7)},
      .metadata_json = std::string{res.text(row, 8)},
      .prev_hash_hex = detail::bytes_to_hex(prev_hash->data(), prev_hash->size()),
      .entry_hash_hex = detail::bytes_to_hex(entry_hash->data(), entry_hash->size()),
      .recorded_at = std::string{res.text(row, 11)},
  };
}

[[nodiscard]] auto checkpoint_request_fingerprint(std::int64_t up_to_seq,
                                                  std::string_view signing_key_id)
    -> std::string {
  const std::string up_to_text = std::to_string(up_to_seq);
  const std::array<std::string_view, 2> parts{up_to_text, signing_key_id};
  return detail::fingerprint_fields(parts);
}

[[nodiscard]] auto build_checkpoint_response(const AuditCheckpoint& cp,
                                             std::string_view request_fingerprint) -> std::string {
  detail::JsonObject obj;
  obj.emplace("checkpoint_id", detail::JsonValue{cp.checkpoint_id});
  obj.emplace("created_at", detail::JsonValue{cp.created_at});
  obj.emplace("ed25519_signature_base64", detail::JsonValue{cp.ed25519_signature_base64});
  obj.emplace("from_seq", detail::JsonValue{cp.from_seq});
  obj.emplace("request_fingerprint", detail::JsonValue{std::string{request_fingerprint}});
  obj.emplace("signing_key_id", detail::JsonValue{cp.signing_key_id});
  obj.emplace("tip_hash_hex", detail::JsonValue{cp.tip_hash_hex});
  obj.emplace("to_seq", detail::JsonValue{cp.to_seq});
  return detail::to_canonical_json(detail::JsonValue{std::move(obj)});
}

[[nodiscard]] auto parse_checkpoint_response(std::string_view ref,
                                             std::string_view expected_fingerprint)
    -> Result<AuditCheckpoint> {
  auto parsed = detail::parse_json_strict(ref);
  if (!parsed.has_value() || !parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for CreateAuditCheckpoint"));
  }
  const auto& obj = parsed->as_object();
  const auto id_it = obj.find("checkpoint_id");
  const auto created_it = obj.find("created_at");
  const auto sig_it = obj.find("ed25519_signature_base64");
  const auto from_it = obj.find("from_seq");
  const auto fp_it = obj.find("request_fingerprint");
  const auto key_it = obj.find("signing_key_id");
  const auto tip_it = obj.find("tip_hash_hex");
  const auto to_it = obj.find("to_seq");
  if (id_it == obj.end() || !id_it->second.is_string() || created_it == obj.end() ||
      !created_it->second.is_string() || sig_it == obj.end() || !sig_it->second.is_string() ||
      from_it == obj.end() || !from_it->second.is_int() || key_it == obj.end() ||
      !key_it->second.is_string() || tip_it == obj.end() || !tip_it->second.is_string() ||
      to_it == obj.end() || !to_it->second.is_int() || fp_it == obj.end() ||
      !fp_it->second.is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for CreateAuditCheckpoint"));
  }
  if (fp_it->second.as_string() != expected_fingerprint) {
    return std::unexpected(Error::make(
        ErrorCode::conflict,
        "idempotency_key was already used for a different CreateAuditCheckpoint request"));
  }
  if (from_it->second.as_int() <= 0 || to_it->second.as_int() < from_it->second.as_int()) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "invalid checkpoint sequence range in idempotency response"));
  }
  return AuditCheckpoint{
      .checkpoint_id = id_it->second.as_string(),
      .from_seq = from_it->second.as_int(),
      .to_seq = to_it->second.as_int(),
      .tip_hash_hex = tip_it->second.as_string(),
      .ed25519_signature_base64 = sig_it->second.as_string(),
      .signing_key_id = key_it->second.as_string(),
      .created_at = created_it->second.as_string(),
  };
}

[[nodiscard]] auto resolve_checkpoint_caller_service(const cms::authz::ActorContext& actor,
                                                     const MutationCallContext& context)
    -> std::string {
  if (!context.caller_service.empty()) {
    return context.caller_service;
  }
  if (!actor.service_name.empty()) {
    return actor.service_name;
  }
  if (actor.kind == cms::authz::ActorKind::peer_unix) {
    return "cmsctl";
  }
  return "control";
}

}  // namespace

auto redact_and_canonicalize_audit_metadata(std::string_view metadata_json)
    -> Result<std::string> {
  const std::string_view raw = detail::trim_ascii(metadata_json);
  if (raw.empty()) {
    return std::string{"{}"};
  }
  auto parsed = detail::parse_json_strict(raw);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (!parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "audit metadata_json must be a JSON object"));
  }
  redact_json_node(*parsed);
  return detail::to_canonical_json(*parsed);
}

auto compute_audit_entry_hash(const std::array<std::uint8_t, AUDIT_HASH_BYTES>& prev_hash,
                              const AuditEntryFields& fields)
    -> std::array<std::uint8_t, AUDIT_HASH_BYTES> {
  crypto_hash_sha256_state state;
  crypto_hash_sha256_init(&state);
  crypto_hash_sha256_update(&state, prev_hash.data(), prev_hash.size());
  update_length_prefixed(state, fields.source_service);
  update_length_prefixed(state, fields.actor_kind);
  update_length_prefixed(state, fields.actor_id);
  update_length_prefixed(state, fields.action);
  update_length_prefixed(state, fields.target_kind);
  update_length_prefixed(state, fields.target_id);
  update_length_prefixed(state, fields.outcome);
  update_length_prefixed(state, fields.canonical_metadata_json);
  update_length_prefixed(state, fields.request_id);
  std::array<std::uint8_t, AUDIT_HASH_BYTES> digest{};
  crypto_hash_sha256_final(&state, digest.data());
  return digest;
}

auto resolve_audit_source_service(const cms::authz::ActorContext& actor,
                                  std::string_view verified_mtls_peer_san,
                                  std::string_view claimed_source_service) -> Result<std::string> {
  if (actor.kind == cms::authz::ActorKind::peer_unix) {
    if (!claimed_source_service.empty() && claimed_source_service != "cmsctl") {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied,
          "peer_unix audit entries must bind source_service to 'cmsctl'"));
    }
    return std::string{"cmsctl"};
  }
  if (verified_mtls_peer_san.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "verified mTLS peer SAN is required for non-peer_unix audit entries"));
  }
  if (!claimed_source_service.empty() && claimed_source_service != verified_mtls_peer_san) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "claimed source_service does not match verified mTLS peer SAN"));
  }
  return std::string{verified_mtls_peer_san};
}

auto format_checkpoint_message(std::int64_t from_seq, std::int64_t to_seq,
                               const std::array<std::uint8_t, AUDIT_HASH_BYTES>& tip_hash)
    -> std::string {
  std::string out;
  out.reserve(32 + (AUDIT_HASH_BYTES * 2));
  out.append(std::to_string(from_seq));
  out.push_back('|');
  out.append(std::to_string(to_seq));
  out.push_back('|');
  out.append(detail::bytes_to_hex(tip_hash.data(), tip_hash.size()));
  return out;
}

auto verify_checkpoint_signature(std::span<const std::uint8_t> public_key, std::int64_t from_seq,
                                 std::int64_t to_seq,
                                 const std::array<std::uint8_t, AUDIT_HASH_BYTES>& tip_hash,
                                 std::span<const std::uint8_t> signature) noexcept -> bool {
  if (public_key.size() != cms::crypto::ED25519_PUBLIC_KEY_BYTES ||
      signature.size() != AUDIT_SIGNATURE_BYTES || from_seq <= 0 || to_seq < from_seq) {
    return false;
  }
  if (sodium_init() < 0) {
    return false;
  }
  const std::string message = format_checkpoint_message(from_seq, to_seq, tip_hash);
  return crypto_sign_verify_detached(
             signature.data(), reinterpret_cast<const unsigned char*>(message.data()),
             message.size(), public_key.data()) == 0;
}

AuditLedger::AuditLedger(std::shared_ptr<cms::db::PgPool> audit_writer_pool,
                         std::shared_ptr<cms::db::PgPool> app_pool)
    : audit_writer_pool_(std::move(audit_writer_pool)), app_pool_(std::move(app_pool)) {}

auto AuditLedger::append_entry(const AppendAuditInput& input) -> Result<AppendedAuditEntry> {
  if (!audit_writer_pool_) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "audit writer connection pool is null"));
  }
  auto source_service = resolve_audit_source_service(input.actor, input.verified_mtls_peer_san,
                                                     input.claimed_source_service);
  if (!source_service.has_value()) {
    return std::unexpected(source_service.error());
  }
  const std::string_view actor_kind = cms::authz::actor_kind_to_string(input.actor.kind);
  if (actor_kind.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "audit actor_kind must be specified"));
  }
  if (detail::trim_ascii(input.actor.principal_id).empty() ||
      detail::trim_ascii(input.action).empty() ||
      detail::trim_ascii(input.target_kind).empty() ||
      detail::trim_ascii(input.target_id).empty() ||
      detail::trim_ascii(input.request_id).empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "audit entry requires non-empty actor_id, action, target_kind, target_id, and request_id"));
  }
  if (!is_valid_outcome(input.outcome)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid audit outcome: " + input.outcome));
  }
  auto canonical_metadata = redact_and_canonicalize_audit_metadata(input.metadata_json);
  if (!canonical_metadata.has_value()) {
    return std::unexpected(canonical_metadata.error());
  }
  const AuditEntryFields fields{
      .source_service = *source_service,
      .actor_kind = std::string{actor_kind},
      .actor_id = input.actor.principal_id,
      .action = input.action,
      .target_kind = input.target_kind,
      .target_id = input.target_id,
      .outcome = input.outcome,
      .canonical_metadata_json = *canonical_metadata,
      .request_id = input.request_id,
  };
  const std::string request_fingerprint = append_request_fingerprint(fields);

  auto conn = audit_writer_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  auto lock_res =
      tx->exec_params("SELECT pg_advisory_xact_lock(hashtext('cms_control.audit_log.chain'))", {});
  if (!lock_res.has_value()) {
    return std::unexpected(lock_res.error());
  }
  if (auto idem_locked = detail::lock_idempotency_key(*tx, *source_service, "AppendAuditEntry",
                                                      input.idempotency_key);
      !idem_locked.has_value()) {
    return std::unexpected(idem_locked.error());
  }
  auto replayed = detail::load_idempotency_response(*tx, *source_service, "AppendAuditEntry",
                                                    input.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto replay = parse_append_response_ref(**replayed);
    if (!replay.has_value()) {
      return std::unexpected(replay.error());
    }
    if (replay->fingerprint != request_fingerprint) {
      return std::unexpected(Error::make(
          ErrorCode::conflict,
          "idempotency_key was already used for a different AppendAuditEntry request"));
    }
    auto existing = load_appended_entry_in_tx(*tx, replay->seq);
    if (!existing.has_value()) {
      return std::unexpected(existing.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return *existing;
  }

  auto tip_res = tx->exec_params(
      "SELECT entry_hash FROM audit.audit_log ORDER BY audit.audit_log.seq DESC LIMIT 1", {});
  if (!tip_res.has_value()) {
    return std::unexpected(tip_res.error());
  }

  std::array<std::uint8_t, AUDIT_HASH_BYTES> prev_hash{};
  if (tip_res->row_count() > 0) {
    auto tip_bytes = tip_res->bytea(0, 0);
    if (!tip_bytes.has_value()) {
      return std::unexpected(tip_bytes.error());
    }
    auto parsed_prev = to_hash_array(*tip_bytes);
    if (!parsed_prev.has_value()) {
      return std::unexpected(parsed_prev.error());
    }
    prev_hash = *parsed_prev;
  }

  const auto entry_hash = compute_audit_entry_hash(prev_hash, fields);

  const std::array<cms::db::PgParam, 11> insert_params{
      cms::db::PgParam::text(fields.source_service),
      cms::db::PgParam::text(fields.actor_kind),
      cms::db::PgParam::text(fields.actor_id),
      cms::db::PgParam::text(fields.action),
      cms::db::PgParam::text(fields.target_kind),
      cms::db::PgParam::text(fields.target_id),
      cms::db::PgParam::text(fields.outcome),
      cms::db::PgParam::text(fields.canonical_metadata_json),
      cms::db::PgParam::text(fields.request_id),
      cms::db::PgParam::binary(as_byte_span(prev_hash.data(), prev_hash.size())),
      cms::db::PgParam::binary(as_byte_span(entry_hash.data(), entry_hash.size())),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO audit.audit_log ("
      "  source_service, actor_kind, actor_id, action, target_kind, target_id,"
      "  outcome, metadata_json, request_id, prev_hash, entry_hash"
      ") VALUES ("
      "  $1, $2, $3, $4, $5, $6, $7, $8::jsonb, $9, $10::bytea, $11::bytea"
      ") RETURNING seq::text, recorded_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  auto seq = parse_int64_exact(inserted->text(0, 0));
  if (!seq.has_value()) {
    return std::unexpected(seq.error());
  }
  const std::string recorded_at{inserted->text(0, 1)};
  const std::string entry_hash_hex = detail::bytes_to_hex(entry_hash.data(), entry_hash.size());
  const std::string prev_hash_hex = detail::bytes_to_hex(prev_hash.data(), prev_hash.size());
  const std::string append_ref = build_append_response_ref(*seq, request_fingerprint);
  if (auto stored = detail::store_idempotency_response(*tx, *source_service, "AppendAuditEntry",
                                                       input.idempotency_key, append_ref);
      !stored.has_value()) {
    return std::unexpected(stored.error());
  }

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return AppendedAuditEntry{
      .seq = *seq,
      .recorded_at = recorded_at,
      .source_service = std::move(*source_service),
      .prev_hash_hex = prev_hash_hex,
      .entry_hash_hex = entry_hash_hex,
  };
}

auto AuditLedger::verify_chain(std::int64_t from_seq, std::int64_t to_seq) const
    -> Result<AuditVerifyResult> {
  if (from_seq < 0 || to_seq < 0 || (from_seq > 0 && to_seq > 0 && to_seq < from_seq)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid audit verification sequence range"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }

  std::array<std::uint8_t, AUDIT_HASH_BYTES> expected_prev{};
  const std::int64_t start_seq = from_seq <= 0 ? 1 : from_seq;
  if (start_seq > 1) {
    const std::array<cms::db::PgParam, 1> pred_params{cms::db::PgParam::int64(start_seq - 1)};
    auto pred = conn->exec_params(
        "SELECT entry_hash FROM audit.audit_log WHERE seq = $1::bigint", pred_params);
    if (!pred.has_value()) {
      return std::unexpected(pred.error());
    }
    if (pred->row_count() == 0) {
      return AuditVerifyResult{
          .valid = false,
          .checked_count = 0,
          .broken_at_seq = start_seq,
          .detail = "missing predecessor entry before start_seq",
      };
    }
    auto pred_bytes = pred->bytea(0, 0);
    if (!pred_bytes.has_value()) {
      return std::unexpected(pred_bytes.error());
    }
    auto parsed_pred = to_hash_array(*pred_bytes);
    if (!parsed_pred.has_value()) {
      return std::unexpected(parsed_pred.error());
    }
    expected_prev = *parsed_pred;
  }

  std::int64_t checked = 0;
  std::int64_t cursor = start_seq;
  while (to_seq == 0 || cursor <= to_seq) {
    Result<cms::db::PgResult> rows =
        std::unexpected(Error::make(ErrorCode::internal, "uninitialized query"));
    if (to_seq > 0) {
      const std::array<cms::db::PgParam, 3> params{
          cms::db::PgParam::int64(cursor),
          cms::db::PgParam::int64(to_seq),
          cms::db::PgParam::int32(VERIFY_BATCH_SIZE),
      };
      rows = conn->exec_params(
          "SELECT seq::text, source_service, actor_kind, actor_id, action, target_kind,"
          "       target_id, outcome, metadata_json::text, request_id, prev_hash, entry_hash"
          "  FROM audit.audit_log"
          " WHERE seq >= $1::bigint AND seq <= $2::bigint"
          " ORDER BY audit.audit_log.seq ASC"
          " LIMIT $3::int",
          params);
    } else {
      const std::array<cms::db::PgParam, 2> params{
          cms::db::PgParam::int64(cursor),
          cms::db::PgParam::int32(VERIFY_BATCH_SIZE),
      };
      rows = conn->exec_params(
          "SELECT seq::text, source_service, actor_kind, actor_id, action, target_kind,"
          "       target_id, outcome, metadata_json::text, request_id, prev_hash, entry_hash"
          "  FROM audit.audit_log"
          " WHERE seq >= $1::bigint"
          " ORDER BY audit.audit_log.seq ASC"
          " LIMIT $2::int",
          params);
    }
    if (!rows.has_value()) {
      return std::unexpected(rows.error());
    }
    if (rows->row_count() == 0) {
      break;
    }

    std::int64_t last_seq = cursor - 1;
    for (int row = 0; row < rows->row_count(); ++row) {
      auto seq = parse_int64_exact(rows->text(row, 0));
      if (!seq.has_value()) {
        return std::unexpected(seq.error());
      }
      auto prev_bytes = rows->bytea(row, 10);
      auto entry_bytes = rows->bytea(row, 11);
      if (!prev_bytes.has_value() || !entry_bytes.has_value()) {
        return std::unexpected(
            Error::make(ErrorCode::internal, "corrupt hash bytea in audit_log"));
      }
      auto stored_prev = to_hash_array(*prev_bytes);
      auto stored_entry = to_hash_array(*entry_bytes);
      if (!stored_prev.has_value() || !stored_entry.has_value()) {
        return std::unexpected(
            Error::make(ErrorCode::internal, "invalid hash length in audit_log"));
      }
      if (sodium_memcmp(stored_prev->data(), expected_prev.data(), AUDIT_HASH_BYTES) != 0) {
        return AuditVerifyResult{
            .valid = false,
            .checked_count = checked,
            .broken_at_seq = *seq,
            .detail = "prev_hash mismatch",
        };
      }

      auto meta_parsed = detail::parse_json_strict(rows->text(row, 8));
      if (!meta_parsed.has_value() || !meta_parsed->is_object()) {
        return AuditVerifyResult{
            .valid = false,
            .checked_count = checked,
            .broken_at_seq = *seq,
            .detail = "invalid metadata_json object",
        };
      }

      const AuditEntryFields fields{
          .source_service = std::string{rows->text(row, 1)},
          .actor_kind = std::string{rows->text(row, 2)},
          .actor_id = std::string{rows->text(row, 3)},
          .action = std::string{rows->text(row, 4)},
          .target_kind = std::string{rows->text(row, 5)},
          .target_id = std::string{rows->text(row, 6)},
          .outcome = std::string{rows->text(row, 7)},
          .canonical_metadata_json = detail::to_canonical_json(*meta_parsed),
          .request_id = std::string{rows->text(row, 9)},
      };
      const auto recomputed = compute_audit_entry_hash(*stored_prev, fields);
      if (sodium_memcmp(recomputed.data(), stored_entry->data(), AUDIT_HASH_BYTES) != 0) {
        return AuditVerifyResult{
            .valid = false,
            .checked_count = checked,
            .broken_at_seq = *seq,
            .detail = "entry_hash mismatch",
        };
      }

      expected_prev = *stored_entry;
      last_seq = *seq;
      ++checked;
    }

    if (rows->row_count() < VERIFY_BATCH_SIZE) {
      break;
    }
    cursor = last_seq + 1;
  }

  return AuditVerifyResult{
      .valid = true,
      .checked_count = checked,
      .broken_at_seq = 0,
      .detail = "ok",
  };
}

auto AuditLedger::list_entries(const AuditListFilter& filter) const -> Result<AuditListPage> {
  std::int32_t page_size = filter.page_size == 0 ? DEFAULT_AUDIT_PAGE_SIZE : filter.page_size;
  if (page_size < 0 || page_size > MAX_AUDIT_PAGE_SIZE) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "page_size must be in [1, " + std::to_string(MAX_AUDIT_PAGE_SIZE) + "]"));
  }
  if (filter.from_unix_micros.has_value() && filter.to_unix_micros.has_value() &&
      *filter.from_unix_micros > *filter.to_unix_micros) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "from_time must not be after to_time"));
  }
  if (!filter.outcome.empty() && !is_valid_outcome(filter.outcome)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid audit outcome filter"));
  }
  std::optional<std::int64_t> cursor;
  if (!filter.page_token.empty()) {
    auto parsed = parse_int64_exact(filter.page_token);
    if (!parsed.has_value() || *parsed <= 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid page_token"));
    }
    cursor = *parsed;
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }

  auto count_where = build_audit_where(filter, std::nullopt);
  auto count_res = conn->exec_params(
      "SELECT count(*)::bigint FROM audit.audit_log" + count_where.clause, count_where.params);
  if (!count_res.has_value()) {
    return std::unexpected(count_res.error());
  }
  auto total = parse_int64_exact(count_res->text(0, 0));
  if (!total.has_value()) {
    return std::unexpected(total.error());
  }

  auto page_where = build_audit_where(filter, cursor);
  page_where.params.push_back(cms::db::PgParam::int32(page_size + 1));
  const std::string list_sql =
      "SELECT seq::text, source_service, actor_kind, actor_id, action, target_kind,"
      "       target_id, outcome, metadata_json::text, prev_hash, entry_hash, recorded_at::text"
      "  FROM audit.audit_log" +
      page_where.clause + " ORDER BY audit.audit_log.seq DESC LIMIT $" +
      std::to_string(page_where.params.size()) + "::int";
  auto rows = conn->exec_params(list_sql, page_where.params);
  if (!rows.has_value()) {
    return std::unexpected(rows.error());
  }

  AuditListPage page;
  page.total = *total;
  const int keep = std::min(rows->row_count(), static_cast<int>(page_size));
  page.has_more = rows->row_count() > static_cast<int>(page_size);
  page.entries.reserve(static_cast<std::size_t>(keep));
  for (int row = 0; row < keep; ++row) {
    auto entry = parse_listed_entry(*rows, row);
    if (!entry.has_value()) {
      return std::unexpected(entry.error());
    }
    page.entries.push_back(std::move(*entry));
  }
  if (page.has_more && !page.entries.empty()) {
    page.next_page_token = std::to_string(page.entries.back().seq);
  }
  return page;
}

auto AuditLedger::create_checkpoint(const cms::authz::ActorContext& actor,
                                    const cms::crypto::Ed25519Keypair& signing_keypair,
                                    std::string_view signing_key_id, std::int64_t up_to_seq,
                                    const MutationCallContext& context)
    -> Result<AuditCheckpoint> {
  if (!cms::authz::can_perform_privileged_control(actor, cms::authz::Capability::audit_read)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied,
                    "audit:read with peer_unix or step_up_elevated admin is required"));
  }
  if (detail::trim_ascii(signing_key_id).empty() ||
      signing_key_id.find('|') != std::string_view::npos ||
      signing_key_id.find('\0') != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "signing_key_id must be valid and non-empty"));
  }
  if (up_to_seq < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "up_to_seq must be non-negative"));
  }
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  auto lock_res =
      tx->exec_params("SELECT pg_advisory_xact_lock(hashtext('cms_control.audit_log.chain'))", {});
  if (!lock_res.has_value()) {
    return std::unexpected(lock_res.error());
  }
  const std::string caller = resolve_checkpoint_caller_service(actor, context);
  const std::string request_fingerprint =
      checkpoint_request_fingerprint(up_to_seq, signing_key_id);
  if (auto idem_locked = detail::lock_idempotency_key(*tx, caller, "CreateAuditCheckpoint",
                                                      context.idempotency_key);
      !idem_locked.has_value()) {
    return std::unexpected(idem_locked.error());
  }
  auto replayed = detail::load_idempotency_response(*tx, caller, "CreateAuditCheckpoint",
                                                    context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto cp = parse_checkpoint_response(**replayed, request_fingerprint);
    if (!cp.has_value()) {
      return std::unexpected(cp.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return *cp;
  }

  auto last_cp = tx->exec_params(
      "SELECT to_seq::text FROM audit.audit_checkpoints"
      " ORDER BY audit.audit_checkpoints.to_seq DESC LIMIT 1",
      {});
  if (!last_cp.has_value()) {
    return std::unexpected(last_cp.error());
  }
  std::int64_t from_seq = 1;
  if (last_cp->row_count() > 0) {
    auto last_to = parse_int64_exact(last_cp->text(0, 0));
    if (!last_to.has_value()) {
      return std::unexpected(last_to.error());
    }
    from_seq = *last_to + 1;
  }

  Result<cms::db::PgResult> tip_row =
      std::unexpected(Error::make(ErrorCode::internal, "uninitialized tip query"));
  if (up_to_seq > 0) {
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::int64(up_to_seq)};
    tip_row = tx->exec_params(
        "SELECT seq::text, entry_hash FROM audit.audit_log WHERE seq = $1::bigint", params);
  } else {
    tip_row = tx->exec_params(
        "SELECT seq::text, entry_hash FROM audit.audit_log ORDER BY audit.audit_log.seq DESC LIMIT 1", {});
  }
  if (!tip_row.has_value()) {
    return std::unexpected(tip_row.error());
  }
  if (tip_row->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "no audit entries available for checkpoint"));
  }

  auto to_seq = parse_int64_exact(tip_row->text(0, 0));
  if (!to_seq.has_value()) {
    return std::unexpected(to_seq.error());
  }
  if (*to_seq < from_seq) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "no new audit entries since previous checkpoint"));
  }

  auto tip_bytes = tip_row->bytea(0, 1);
  if (!tip_bytes.has_value()) {
    return std::unexpected(tip_bytes.error());
  }
  auto tip_hash = to_hash_array(*tip_bytes);
  if (!tip_hash.has_value()) {
    return std::unexpected(tip_hash.error());
  }

  const std::string message = format_checkpoint_message(from_seq, *to_seq, *tip_hash);
  std::array<std::uint8_t, AUDIT_SIGNATURE_BYTES> signature{};
  crypto_sign_detached(signature.data(), nullptr,
                       reinterpret_cast<const unsigned char*>(message.data()), message.size(),
                       signing_keypair.secret_key().data());

  const std::string checkpoint_id = detail::generate_request_id();
  const std::array<cms::db::PgParam, 6> insert_params{
      cms::db::PgParam::text(checkpoint_id),
      cms::db::PgParam::int64(from_seq),
      cms::db::PgParam::int64(*to_seq),
      cms::db::PgParam::binary(as_byte_span(tip_hash->data(), tip_hash->size())),
      cms::db::PgParam::binary(as_byte_span(signature.data(), signature.size())),
      cms::db::PgParam::text(signing_key_id),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO audit.audit_checkpoints ("
      "  id, from_seq, to_seq, tip_hash, ed25519_signature, signing_key_id"
      ") VALUES ($1::uuid, $2::bigint, $3::bigint, $4::bytea, $5::bytea, $6)"
      " RETURNING created_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const std::string created_at{inserted->text(0, 0)};
  const AuditCheckpoint checkpoint{
      .checkpoint_id = checkpoint_id,
      .from_seq = from_seq,
      .to_seq = *to_seq,
      .tip_hash_hex = detail::bytes_to_hex(tip_hash->data(), tip_hash->size()),
      .ed25519_signature_base64 = base64_encode(signature),
      .signing_key_id = std::string{signing_key_id},
      .created_at = created_at,
  };
  const std::string response_ref = build_checkpoint_response(checkpoint, request_fingerprint);
  if (auto stored = detail::store_idempotency_response(*tx, caller, "CreateAuditCheckpoint",
                                                       context.idempotency_key, response_ref);
      !stored.has_value()) {
    return std::unexpected(stored.error());
  }

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return checkpoint;
}

auto AuditLedger::count_default_partition_rows() const -> Result<std::int64_t> {
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto res = conn->exec_params("SELECT count(*)::bigint FROM audit.audit_log_default", {});
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return parse_int64_exact(res->text(0, 0));
}

}  // namespace cms::control
