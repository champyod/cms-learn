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

  auto tip_res = tx->exec_params(
      "SELECT entry_hash FROM audit.audit_log ORDER BY seq DESC LIMIT 1", {});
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

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return AppendedAuditEntry{
      .seq = *seq,
      .recorded_at = recorded_at,
      .source_service = std::move(*source_service),
      .prev_hash_hex = detail::bytes_to_hex(prev_hash.data(), prev_hash.size()),
      .entry_hash_hex = detail::bytes_to_hex(entry_hash.data(), entry_hash.size()),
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
          " ORDER BY seq ASC"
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
          " ORDER BY seq ASC"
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

auto AuditLedger::create_checkpoint(const cms::authz::ActorContext& actor,
                                    const cms::crypto::Ed25519Keypair& signing_keypair,
                                    std::string_view signing_key_id, std::int64_t up_to_seq)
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

  auto last_cp = tx->exec_params(
      "SELECT to_seq::text FROM audit.audit_checkpoints ORDER BY to_seq DESC LIMIT 1", {});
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
        "SELECT seq::text, entry_hash FROM audit.audit_log ORDER BY seq DESC LIMIT 1", {});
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

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return AuditCheckpoint{
      .checkpoint_id = checkpoint_id,
      .from_seq = from_seq,
      .to_seq = *to_seq,
      .tip_hash_hex = detail::bytes_to_hex(tip_hash->data(), tip_hash->size()),
      .ed25519_signature_base64 = base64_encode(signature),
      .signing_key_id = std::string{signing_key_id},
      .created_at = created_at,
  };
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
