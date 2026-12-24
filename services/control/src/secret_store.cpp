#include <cms/control/secret_store.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include "idempotency.hpp"
#include "json_util.hpp"

namespace cms::control {
namespace {

constexpr std::size_t MAX_SECRET_KEY_LENGTH = 128;
constexpr std::int64_t SECRET_ROTATE_LOCK_KEY = 0x434D535345435245LL;

class ScopedWipe {
 public:
  ScopedWipe(void* ptr, std::size_t size) noexcept : ptr_(ptr), size_(size) {}
  ScopedWipe(const ScopedWipe&) = delete;
  auto operator=(const ScopedWipe&) -> ScopedWipe& = delete;
  ScopedWipe(ScopedWipe&&) = delete;
  auto operator=(ScopedWipe&&) -> ScopedWipe& = delete;
  ~ScopedWipe() {
    if (ptr_ != nullptr && size_ > 0) {
      sodium_memzero(ptr_, size_);
    }
  }

 private:
  void* ptr_;
  std::size_t size_;
};

[[nodiscard]] auto check_secret_write(const cms::authz::ActorContext& actor) -> Result<void> {
  if (!cms::authz::can_perform_privileged_control(actor,
                                                    cms::authz::Capability::settings_secret_write)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "settings:secret_write with peer_unix or step_up_elevated admin is required"));
  }
  return {};
}

[[nodiscard]] auto check_secret_read(const cms::authz::ActorContext& actor) -> Result<void> {
  if (cms::authz::can_perform_privileged_control(
          actor, cms::authz::Capability::settings_secret_write)) {
    return {};
  }
  if (actor.kind == cms::authz::ActorKind::service && !actor.principal_id.empty() &&
      actor.effective_caps.has(cms::authz::Capability::settings_secret_write)) {
    return {};
  }
  return std::unexpected(Error::make(
      ErrorCode::permission_denied,
      "settings:secret_write with authorized service, peer_unix, or step_up_elevated admin is required"));
}

[[nodiscard]] auto parse_int32_exact(std::string_view text) -> Result<std::int32_t> {
  std::int32_t out = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  if (ec != std::errc{} || ptr != text.data() + text.size() || out <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid key_version read from sealed_secrets"));
  }
  return out;
}

[[nodiscard]] auto as_byte_span(const std::uint8_t* data, std::size_t size) noexcept
    -> std::span<const std::byte> {
  return std::span<const std::byte>{reinterpret_cast<const std::byte*>(data), size};
}

[[nodiscard]] auto copy_bytes_to_u8(const std::vector<std::byte>& src)
    -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out(src.size());
  std::transform(src.begin(), src.end(), out.begin(), [](std::byte b) {
    return static_cast<std::uint8_t>(b);
  });
  return out;
}

template <std::size_t N>
[[nodiscard]] auto copy_bytes_to_array(const std::vector<std::byte>& src,
                                       std::string_view field_name)
    -> Result<std::array<std::uint8_t, N>> {
  if (src.size() != N) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "sealed_secrets field '" + std::string{field_name} +
                                           "' has unexpected length"));
  }
  std::array<std::uint8_t, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    out[i] = static_cast<std::uint8_t>(src[i]);
  }
  return out;
}

[[nodiscard]] auto build_record_from_row(const cms::db::PgResult& res, int row)
    -> Result<cms::crypto::EnvelopeRecord> {
  const std::string secret_key{res.text(row, 0)};
  auto key_version = parse_int32_exact(res.text(row, 1));
  if (!key_version.has_value()) {
    return std::unexpected(key_version.error());
  }
  const std::string master_key_id{res.text(row, 2)};
  const std::string stored_aad{res.text(row, 7)};

  auto expected_aad = cms::crypto::canonical_aad(
      secret_key, static_cast<std::uint64_t>(*key_version), master_key_id);
  if (!expected_aad.has_value()) {
    return std::unexpected(expected_aad.error());
  }
  if (stored_aad != *expected_aad) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied,
                    "sealed_secrets AAD metadata mismatch for key: " + secret_key));
  }

  auto wrapped_raw = res.bytea(row, 3);
  auto dek_nonce_raw = res.bytea(row, 4);
  auto ciphertext_raw = res.bytea(row, 5);
  auto value_nonce_raw = res.bytea(row, 6);
  if (!wrapped_raw.has_value() || !dek_nonce_raw.has_value() || !ciphertext_raw.has_value() ||
      !value_nonce_raw.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt bytea in sealed_secrets"));
  }

  auto wrapped =
      copy_bytes_to_array<cms::crypto::WRAPPED_DEK_BYTES>(*wrapped_raw, "wrapped_dek");
  auto dek_nonce = copy_bytes_to_array<cms::crypto::NONCE_BYTES>(*dek_nonce_raw, "dek_nonce");
  auto value_nonce =
      copy_bytes_to_array<cms::crypto::NONCE_BYTES>(*value_nonce_raw, "value_nonce");
  if (!wrapped.has_value() || !dek_nonce.has_value() || !value_nonce.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid envelope field length"));
  }

  cms::crypto::EnvelopeRecord record;
  record.secret_key = secret_key;
  record.key_version = static_cast<std::uint64_t>(*key_version);
  record.master_key_id = master_key_id;
  record.wrapped_dek = *wrapped;
  record.dek_nonce = *dek_nonce;
  record.value_nonce = *value_nonce;
  record.ciphertext = copy_bytes_to_u8(*ciphertext_raw);
  return record;
}


[[nodiscard]] auto resolve_secret_caller_service(const cms::authz::ActorContext& actor,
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

[[nodiscard]] auto build_secret_meta_response(const std::string& secret_key,
                                              const SealedSecretMeta& meta) -> std::string {
  detail::JsonObject obj;
  obj.emplace("key_version", detail::JsonValue{static_cast<std::int64_t>(meta.key_version)});
  obj.emplace("master_key_id", detail::JsonValue{meta.master_key_id});
  obj.emplace("secret_key", detail::JsonValue{secret_key});
  obj.emplace("updated_at", detail::JsonValue{meta.updated_at});
  return detail::to_canonical_json(detail::JsonValue{std::move(obj)});
}

[[nodiscard]] auto parse_secret_meta_response(std::string_view response_ref,
                                              std::string_view expected_key)
    -> Result<SealedSecretMeta> {
  auto parsed = detail::parse_json_strict(response_ref);
  if (!parsed.has_value() || !parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for PutSealedSecret"));
  }
  const auto& obj = parsed->as_object();
  const auto key_it = obj.find("secret_key");
  const auto master_it = obj.find("master_key_id");
  const auto version_it = obj.find("key_version");
  const auto updated_it = obj.find("updated_at");
  if (key_it == obj.end() || !key_it->second.is_string() || master_it == obj.end() ||
      !master_it->second.is_string() || version_it == obj.end() || !version_it->second.is_int() ||
      updated_it == obj.end() || !updated_it->second.is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for PutSealedSecret"));
  }
  if (key_it->second.as_string() != expected_key) {
    return std::unexpected(Error::make(
        ErrorCode::conflict, "idempotency_key was already used for a different secret_key"));
  }
  const auto version = version_it->second.as_int();
  if (version <= 0 || version > std::numeric_limits<std::int32_t>::max()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt key_version in idempotency response"));
  }
  return SealedSecretMeta{
      .secret_key = key_it->second.as_string(),
      .key_version = static_cast<std::int32_t>(version),
      .master_key_id = master_it->second.as_string(),
      .updated_at = updated_it->second.as_string(),
  };
}

[[nodiscard]] auto build_rotate_response(const RotateSealResult& result) -> std::string {
  detail::JsonObject obj;
  obj.emplace("active_master_key_id", detail::JsonValue{result.active_master_key_id});
  obj.emplace("rewrapped_secret_count",
              detail::JsonValue{static_cast<std::int64_t>(result.rewrapped_secret_count)});
  return detail::to_canonical_json(detail::JsonValue{std::move(obj)});
}

[[nodiscard]] auto parse_rotate_response(std::string_view response_ref)
    -> Result<RotateSealResult> {
  auto parsed = detail::parse_json_strict(response_ref);
  if (!parsed.has_value() || !parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for RotateSealKey"));
  }
  const auto& obj = parsed->as_object();
  const auto active_it = obj.find("active_master_key_id");
  const auto count_it = obj.find("rewrapped_secret_count");
  if (active_it == obj.end() || !active_it->second.is_string() || count_it == obj.end() ||
      !count_it->second.is_int()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt idempotency response for RotateSealKey"));
  }
  const auto count = count_it->second.as_int();
  if (count < 0 || count > std::numeric_limits<std::int32_t>::max()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "corrupt rewrapped_secret_count in idempotency response"));
  }
  return RotateSealResult{
      .active_master_key_id = active_it->second.as_string(),
      .rewrapped_secret_count = static_cast<std::int32_t>(count),
  };
}

}  // namespace

auto validate_secret_key(std::string_view secret_key) -> Result<void> {
  if (secret_key.empty() || secret_key.size() > MAX_SECRET_KEY_LENGTH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "secret_key length must be in [1, 128]"));
  }
  if (secret_key.find('|') != std::string_view::npos ||
      secret_key.find('\0') != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "secret_key must not contain '|' or null bytes"));
  }
  const char first = secret_key.front();
  const bool valid_first = (first >= 'a' && first <= 'z') || (first >= '0' && first <= '9');
  if (!valid_first) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "secret_key must start with lowercase alphanumeric character"));
  }
  for (const char ch : secret_key) {
    const bool valid_char = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' ||
                            ch == '_' || ch == '-';
    if (!valid_char) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument,
                      "secret_key may contain only [a-z0-9._-] characters"));
    }
  }
  return {};
}

SecretStore::SecretStore(std::shared_ptr<cms::db::PgPool> app_pool,
                         cms::crypto::MasterKeyRing initial_ring)
    : app_pool_(std::move(app_pool)), sealer_(std::move(initial_ring)) {}

auto SecretStore::put_secret(const cms::authz::ActorContext& actor, std::string_view secret_key,
                             std::string_view plaintext, std::string_view reason,
                             const MutationCallContext& context) -> Result<SealedSecretMeta> {
  if (auto auth = check_secret_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (auto valid_key = validate_secret_key(secret_key); !valid_key.has_value()) {
    return std::unexpected(valid_key.error());
  }
  if (detail::trim_ascii(reason).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "reason must be non-empty"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "secret app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  const std::array<cms::db::PgParam, 1> lock_params{
      cms::db::PgParam::int64(SECRET_ROTATE_LOCK_KEY)};
  if (auto locked = tx->exec_params("SELECT pg_advisory_xact_lock_shared($1::bigint)", lock_params);
      !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::string caller = resolve_secret_caller_service(actor, context);
  if (auto idem_locked = detail::lock_idempotency_key(*tx, caller, "PutSealedSecret",
                                                      context.idempotency_key);
      !idem_locked.has_value()) {
    return std::unexpected(idem_locked.error());
  }
  auto replayed = detail::load_idempotency_response(*tx, caller, "PutSealedSecret",
                                                    context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto meta = parse_secret_meta_response(**replayed, secret_key);
    if (!meta.has_value()) {
      return std::unexpected(meta.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return *meta;
  }

  const std::array<cms::db::PgParam, 1> lookup_params{cms::db::PgParam::text(secret_key)};
  auto existing = tx->exec_params(
      "SELECT key_version::text FROM sealed_secrets WHERE secret_key = $1 FOR UPDATE",
      lookup_params);
  if (!existing.has_value()) {
    return std::unexpected(existing.error());
  }

  std::int32_t next_version = 1;
  if (existing->row_count() > 0) {
    auto cur_version = parse_int32_exact(existing->text(0, 0));
    if (!cur_version.has_value()) {
      return std::unexpected(cur_version.error());
    }
    if (*cur_version == std::numeric_limits<std::int32_t>::max()) {
      return std::unexpected(
          Error::make(ErrorCode::conflict, "secret key_version overflow for key"));
    }
    next_version = *cur_version + 1;
  }

  Result<cms::crypto::EnvelopeRecord> sealed = std::unexpected(
      Error::make(ErrorCode::internal, "uninitialized seal result"));
  {
    std::lock_guard lock{sealer_mutex_};
    sealed = sealer_.seal(secret_key, static_cast<std::uint64_t>(next_version), plaintext);
  }
  if (!sealed.has_value()) {
    return std::unexpected(sealed.error());
  }

  auto aad = cms::crypto::canonical_aad(
      secret_key, static_cast<std::uint64_t>(next_version), sealed->master_key_id);
  if (!aad.has_value()) {
    return std::unexpected(aad.error());
  }

  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);
  const std::array<cms::db::PgParam, 12> upsert_params{
      cms::db::PgParam::text(secret_key),
      cms::db::PgParam::int32(next_version),
      cms::db::PgParam::text(sealed->master_key_id),
      cms::db::PgParam::text(CIPHER_ALGORITHM_XCHACHA20),
      cms::db::PgParam::binary(
          as_byte_span(sealed->wrapped_dek.data(), sealed->wrapped_dek.size())),
      cms::db::PgParam::binary(as_byte_span(sealed->dek_nonce.data(), sealed->dek_nonce.size())),
      cms::db::PgParam::binary(as_byte_span(sealed->ciphertext.data(), sealed->ciphertext.size())),
      cms::db::PgParam::binary(
          as_byte_span(sealed->value_nonce.data(), sealed->value_nonce.size())),
      cms::db::PgParam::text(*aad),
      cms::db::PgParam::text(actor_kind),
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(reason),
  };

  auto upserted = tx->exec_params(
      "INSERT INTO sealed_secrets ("
      "  secret_key, key_version, master_key_id, cipher_algorithm,"
      "  wrapped_dek, dek_nonce, ciphertext, value_nonce, aad_text,"
      "  updated_by_kind, updated_by_id, reason, updated_at"
      ") VALUES ("
      "  $1, $2::int, $3, $4, $5::bytea, $6::bytea, $7::bytea, $8::bytea, $9,"
      "  $10, $11, $12, now()"
      ") ON CONFLICT (secret_key) DO UPDATE SET"
      "  key_version = EXCLUDED.key_version,"
      "  master_key_id = EXCLUDED.master_key_id,"
      "  cipher_algorithm = EXCLUDED.cipher_algorithm,"
      "  wrapped_dek = EXCLUDED.wrapped_dek,"
      "  dek_nonce = EXCLUDED.dek_nonce,"
      "  ciphertext = EXCLUDED.ciphertext,"
      "  value_nonce = EXCLUDED.value_nonce,"
      "  aad_text = EXCLUDED.aad_text,"
      "  updated_by_kind = EXCLUDED.updated_by_kind,"
      "  updated_by_id = EXCLUDED.updated_by_id,"
      "  reason = EXCLUDED.reason,"
      "  updated_at = now()"
      " RETURNING updated_at::text",
      upsert_params);
  if (!upserted.has_value()) {
    return std::unexpected(upserted.error());
  }
  const std::string updated_at{upserted->text(0, 0)};
  const SealedSecretMeta meta{
      .secret_key = std::string{secret_key},
      .key_version = next_version,
      .master_key_id = std::move(sealed->master_key_id),
      .updated_at = updated_at,
  };
  const std::string response_ref = build_secret_meta_response(meta.secret_key, meta);
  if (auto stored = detail::store_idempotency_response(*tx, caller, "PutSealedSecret",
                                                       context.idempotency_key, response_ref);
      !stored.has_value()) {
    return std::unexpected(stored.error());
  }

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return meta;
}

auto SecretStore::get_secret(const cms::authz::ActorContext& actor, std::string_view secret_key) const
    -> Result<std::string> {
  if (auto auth = check_secret_read(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (auto valid_key = validate_secret_key(secret_key); !valid_key.has_value()) {
    return std::unexpected(valid_key.error());
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "secret app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(secret_key)};
  auto res = conn->exec_params(
      "SELECT secret_key, key_version::text, master_key_id, wrapped_dek, dek_nonce,"
      "       ciphertext, value_nonce, aad_text"
      "  FROM sealed_secrets WHERE secret_key = $1",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "sealed secret not found: " + std::string{secret_key}));
  }

  auto record = build_record_from_row(*res, 0);
  if (!record.has_value()) {
    return std::unexpected(record.error());
  }
  std::lock_guard lock{sealer_mutex_};
  return sealer_.open_string(*record);
}

auto SecretStore::get_secret_metadata(std::string_view secret_key) const
    -> Result<SealedSecretMeta> {
  if (auto valid_key = validate_secret_key(secret_key); !valid_key.has_value()) {
    return std::unexpected(valid_key.error());
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "secret app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(secret_key)};
  auto res = conn->exec_params(
      "SELECT secret_key, key_version::text, master_key_id, updated_at::text"
      "  FROM sealed_secrets WHERE secret_key = $1",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "sealed secret not found: " + std::string{secret_key}));
  }
  auto ver = parse_int32_exact(res->text(0, 1));
  if (!ver.has_value()) {
    return std::unexpected(ver.error());
  }
  return SealedSecretMeta{
      .secret_key = std::string{res->text(0, 0)},
      .key_version = *ver,
      .master_key_id = std::string{res->text(0, 2)},
      .updated_at = std::string{res->text(0, 3)},
  };
}

auto SecretStore::rotate_seal_key(const cms::authz::ActorContext& actor,
                                  const cms::crypto::MasterKeyRing& new_ring,
                                  std::string_view reason, const MutationCallContext& context)
    -> Result<RotateSealResult> {
  if (auto auth = check_secret_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (detail::trim_ascii(reason).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "reason must be non-empty"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "secret app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  if (auto locked = tx->acquire_advisory_xact_lock(SECRET_ROTATE_LOCK_KEY); !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::string caller = resolve_secret_caller_service(actor, context);
  if (auto idem_locked = detail::lock_idempotency_key(*tx, caller, "RotateSealKey",
                                                      context.idempotency_key);
      !idem_locked.has_value()) {
    return std::unexpected(idem_locked.error());
  }
  auto replayed = detail::load_idempotency_response(*tx, caller, "RotateSealKey",
                                                    context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto result = parse_rotate_response(**replayed);
    if (!result.has_value()) {
      return std::unexpected(result.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return *result;
  }

  auto rows = tx->exec_params(
      "SELECT secret_key, key_version::text, master_key_id, wrapped_dek, dek_nonce,"
      "       ciphertext, value_nonce, aad_text"
      "  FROM sealed_secrets ORDER BY secret_key FOR UPDATE",
      {});
  if (!rows.has_value()) {
    return std::unexpected(rows.error());
  }

  cms::crypto::EnvelopeSealer next_sealer{new_ring};
  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);
  std::int32_t rewrapped = 0;

  for (int row = 0; row < rows->row_count(); ++row) {
    auto current = build_record_from_row(*rows, row);
    if (!current.has_value()) {
      return std::unexpected(current.error());
    }
    auto rotated = next_sealer.rewrap_dek(*current);
    if (!rotated.has_value()) {
      return std::unexpected(rotated.error());
    }
    auto new_aad = cms::crypto::canonical_aad(rotated->secret_key, rotated->key_version,
                                              rotated->master_key_id);
    if (!new_aad.has_value()) {
      return std::unexpected(new_aad.error());
    }
    ScopedWipe wipe_ct{rotated->ciphertext.data(), rotated->ciphertext.size()};

    const std::array<cms::db::PgParam, 10> update_params{
        cms::db::PgParam::text(rotated->secret_key),
        cms::db::PgParam::text(rotated->master_key_id),
        cms::db::PgParam::binary(
            as_byte_span(rotated->wrapped_dek.data(), rotated->wrapped_dek.size())),
        cms::db::PgParam::binary(
            as_byte_span(rotated->dek_nonce.data(), rotated->dek_nonce.size())),
        cms::db::PgParam::binary(
            as_byte_span(rotated->ciphertext.data(), rotated->ciphertext.size())),
        cms::db::PgParam::binary(
            as_byte_span(rotated->value_nonce.data(), rotated->value_nonce.size())),
        cms::db::PgParam::text(*new_aad),
        cms::db::PgParam::text(actor_kind),
        cms::db::PgParam::text(actor.principal_id),
        cms::db::PgParam::text(reason),
    };
    auto updated = tx->exec_params(
        "UPDATE sealed_secrets SET"
        "  master_key_id = $2,"
        "  wrapped_dek = $3::bytea,"
        "  dek_nonce = $4::bytea,"
        "  ciphertext = $5::bytea,"
        "  value_nonce = $6::bytea,"
        "  aad_text = $7,"
        "  updated_by_kind = $8,"
        "  updated_by_id = $9,"
        "  reason = $10,"
        "  updated_at = now()"
        " WHERE secret_key = $1",
        update_params);
    if (!updated.has_value()) {
      return std::unexpected(updated.error());
    }
    ++rewrapped;
  }

  const RotateSealResult result{
      .active_master_key_id = std::string{new_ring.primary_id()},
      .rewrapped_secret_count = rewrapped,
  };
  const std::string response_ref = build_rotate_response(result);
  if (auto stored = detail::store_idempotency_response(*tx, caller, "RotateSealKey",
                                                       context.idempotency_key, response_ref);
      !stored.has_value()) {
    return std::unexpected(stored.error());
  }

  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }

  std::lock_guard lock{sealer_mutex_};
  sealer_ = std::move(next_sealer);
  return result;
}

auto SecretStore::active_master_key_id() const -> std::string {
  std::lock_guard lock{sealer_mutex_};
  return std::string{sealer_.key_ring().primary_id()};
}

}  // namespace cms::control
