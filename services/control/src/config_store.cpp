#include <cms/control/config_store.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/db/outbox_store.hpp>
#include <cms/obs/observability.hpp>
#include <cms/store/garage_keys.hpp>

#include "json_util.hpp"
#include "idempotency.hpp"

namespace cms::control {
namespace {

constexpr std::int64_t CONFIG_APPLY_ADVISORY_LOCK_KEY = 0x434D53434F4E4647LL;
constexpr std::string_view DEFAULT_CALLER_SERVICE = "control";

[[nodiscard]] auto find_spec(const std::vector<SettingSpec>& registry, std::string_view key)
    -> const SettingSpec* {
  for (const auto& spec : registry) {
    if (spec.key == key) {
      return &spec;
    }
  }
  return nullptr;
}

[[nodiscard]] auto parse_int64_exact(std::string_view text) -> Result<std::int64_t> {
  std::int64_t out = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid integer value read from database"));
  }
  return out;
}

[[nodiscard]] auto check_settings_write(const cms::authz::ActorContext& actor) -> Result<void> {
  if (!cms::authz::can_perform_privileged_control(actor, cms::authz::Capability::settings_write)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied,
                    "settings:write with peer_unix or step_up_elevated admin is required"));
  }
  return {};
}

[[nodiscard]] auto resolve_caller_service(const cms::authz::ActorContext& actor,
                                          const ConfigCallContext& context) -> std::string {
  if (!context.caller_service.empty()) {
    return context.caller_service;
  }
  if (!actor.service_name.empty()) {
    return actor.service_name;
  }
  if (actor.kind == cms::authz::ActorKind::peer_unix) {
    return "cmsctl";
  }
  return std::string{DEFAULT_CALLER_SERVICE};
}

void append_varint(std::vector<std::byte>& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::byte>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<std::byte>(value));
}

void append_proto_string(std::vector<std::byte>& out, std::uint32_t field_number,
                         std::string_view text) {
  const std::uint64_t tag = (static_cast<std::uint64_t>(field_number) << 3U) | 2U;
  append_varint(out, tag);
  append_varint(out, text.size());
  for (const char ch : text) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
}

void append_proto_int64(std::vector<std::byte>& out, std::uint32_t field_number,
                        std::int64_t value) {
  const std::uint64_t tag = (static_cast<std::uint64_t>(field_number) << 3U) | 0U;
  append_varint(out, tag);
  append_varint(out, static_cast<std::uint64_t>(value));
}

void append_proto_bool(std::vector<std::byte>& out, std::uint32_t field_number, bool value) {
  const std::uint64_t tag = (static_cast<std::uint64_t>(field_number) << 3U) | 0U;
  append_varint(out, tag);
  out.push_back(value ? std::byte{1} : std::byte{0});
}

[[nodiscard]] auto validate_setting_value(const SettingSpec& spec, const detail::JsonValue& val)
    -> Result<void> {
  switch (spec.type) {
    case SettingType::boolean:
      if (!val.is_bool()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument,
                        "setting '" + std::string{spec.key} + "' must be a boolean"));
      }
      return {};
    case SettingType::integer: {
      if (!val.is_int()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument,
                        "setting '" + std::string{spec.key} + "' must be an integer"));
      }
      const std::int64_t ival = val.as_int();
      if (ival < spec.min_int || ival > spec.max_int) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "setting '" + std::string{spec.key} + "' out of range [" +
                std::to_string(spec.min_int) + ", " + std::to_string(spec.max_int) + "]"));
      }
      return {};
    }
    case SettingType::text: {
      if (!val.is_string()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument,
                        "setting '" + std::string{spec.key} + "' must be a string"));
      }
      const auto& text = val.as_string();
      if (text.empty() || text.size() > spec.max_text_length) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "setting '" + std::string{spec.key} + "' length must be in [1, " +
                std::to_string(spec.max_text_length) + "]"));
      }
      if (!spec.allowed_values.empty()) {
        const bool found = std::any_of(spec.allowed_values.begin(), spec.allowed_values.end(),
                                       [&text](std::string_view candidate) {
                                         return candidate == text;
                                       });
        if (!found) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "setting '" + std::string{spec.key} + "' has disallowed value"));
        }
      }
      return {};
    }
  }
  return std::unexpected(Error::make(ErrorCode::internal, "unknown setting type"));
}

[[nodiscard]] auto load_active_version_in_tx(cms::db::PgTransaction& tx)
    -> Result<std::optional<ActiveConfigSnapshot>> {
  auto res = tx.exec_params(
      "SELECT v.version::text, v.snapshot_json::text, v.snapshot_digest_sha256,"
      "       v.rolled_back_from_version::text, v.applied_at::text"
      "  FROM active_config_pointer p"
      "  JOIN config_versions v ON v.version = p.active_version"
      " WHERE p.singleton = true",
      {});
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::optional<ActiveConfigSnapshot>{std::nullopt};
  }
  auto version = parse_int64_exact(res->text(0, 0));
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  ActiveConfigSnapshot snap;
  snap.version = *version;
  snap.snapshot_json = std::string{res->text(0, 1)};
  snap.snapshot_digest_sha256 = std::string{res->text(0, 2)};
  if (!res->is_null(0, 3)) {
    auto prev = parse_int64_exact(res->text(0, 3));
    if (!prev.has_value()) {
      return std::unexpected(prev.error());
    }
    snap.rolled_back_from_version = *prev;
  }
  snap.applied_at = std::string{res->text(0, 4)};
  return std::optional<ActiveConfigSnapshot>{std::move(snap)};
}

[[nodiscard]] auto load_version_in_tx(cms::db::PgTransaction& tx, std::int64_t version)
    -> Result<ActiveConfigSnapshot> {
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::int64(version)};
  auto res = tx.exec_params(
      "SELECT version::text, snapshot_json::text, snapshot_digest_sha256,"
      "       rolled_back_from_version::text, applied_at::text"
      "  FROM config_versions WHERE version = $1::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::not_found,
                    "config version not found: " + std::to_string(version)));
  }
  auto parsed_version = parse_int64_exact(res->text(0, 0));
  if (!parsed_version.has_value()) {
    return std::unexpected(parsed_version.error());
  }
  ActiveConfigSnapshot snap;
  snap.version = *parsed_version;
  snap.snapshot_json = std::string{res->text(0, 1)};
  snap.snapshot_digest_sha256 = std::string{res->text(0, 2)};
  if (!res->is_null(0, 3)) {
    auto prev = parse_int64_exact(res->text(0, 3));
    if (!prev.has_value()) {
      return std::unexpected(prev.error());
    }
    snap.rolled_back_from_version = *prev;
  }
  snap.applied_at = std::string{res->text(0, 4)};
  return snap;
}

[[nodiscard]] auto load_plan_in_tx(cms::db::PgTransaction& tx, std::string_view plan_id,
                                   bool for_update) -> Result<ConfigPlan> {
  const std::string sql =
      for_update
          ? "SELECT id::text, base_version::text, desired_config_json::text, diff_json::text,"
            "       plan_digest_sha256, summary, status, applied_version::text"
            "  FROM config_plans WHERE id = $1::uuid FOR UPDATE"
          : "SELECT id::text, base_version::text, desired_config_json::text, diff_json::text,"
            "       plan_digest_sha256, summary, status, applied_version::text"
            "  FROM config_plans WHERE id = $1::uuid";
  const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(plan_id)};
  auto res = tx.exec_params(sql, params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "config plan not found: " + std::string{plan_id}));
  }
  auto base_ver = parse_int64_exact(res->text(0, 1));
  if (!base_ver.has_value()) {
    return std::unexpected(base_ver.error());
  }
  ConfigPlan plan;
  plan.plan_id = std::string{res->text(0, 0)};
  plan.base_version = *base_ver;
  plan.desired_config_json = std::string{res->text(0, 2)};
  plan.diff_json = std::string{res->text(0, 3)};
  plan.plan_digest_sha256 = std::string{res->text(0, 4)};
  plan.summary = std::string{res->text(0, 5)};
  plan.status = std::string{res->text(0, 6)};
  if (!res->is_null(0, 7)) {
    auto app_ver = parse_int64_exact(res->text(0, 7));
    if (!app_ver.has_value()) {
      return std::unexpected(app_ver.error());
    }
    plan.applied_version = *app_ver;
  }
  auto parsed_diff = detail::parse_json_strict(plan.diff_json);
  if (parsed_diff.has_value() && parsed_diff->is_array()) {
    for (const auto& item : parsed_diff->as_array()) {
      if (!item.is_object()) {
        continue;
      }
      const auto& obj = item.as_object();
      ConfigDiffEntry entry;
      if (const auto it = obj.find("key"); it != obj.end() && it->second.is_string()) {
        entry.key = it->second.as_string();
      }
      if (const auto it = obj.find("kind"); it != obj.end() && it->second.is_string()) {
        entry.kind = it->second.as_string();
      }
      if (const auto it = obj.find("old_value_json"); it != obj.end() && it->second.is_string()) {
        entry.old_value_json = it->second.as_string();
      }
      if (const auto it = obj.find("new_value_json"); it != obj.end() && it->second.is_string()) {
        entry.new_value_json = it->second.as_string();
      }
      if (const auto it = obj.find("requires_restart"); it != obj.end() && it->second.is_bool()) {
        entry.requires_restart = it->second.as_bool();
      }
      plan.diffs.push_back(std::move(entry));
    }
  }
  return plan;
}

[[nodiscard]] auto acquire_config_lock(cms::db::PgTransaction& tx) -> Result<void> {
  return tx.acquire_advisory_xact_lock(CONFIG_APPLY_ADVISORY_LOCK_KEY);
}

[[nodiscard]] auto changed_keys_of(const std::vector<ConfigDiffEntry>& diffs)
    -> std::vector<std::string> {
  std::vector<std::string> keys;
  keys.reserve(diffs.size());
  for (const auto& entry : diffs) {
    keys.push_back(entry.key);
  }
  return keys;
}

[[nodiscard]] auto enqueue_cache_invalidation_events(cms::db::PgTransaction& tx,
                                                     std::string_view aggregate_id,
                                                     std::string_view request_id,
                                                     std::string_view traceparent)
    -> Result<void> {
  constexpr std::array<std::string_view, 2> CACHE_NAMESPACES{"bank", "bank.task"};
  for (const auto cache_namespace : CACHE_NAMESPACES) {
    cms::db::OutboxRecord event;
    event.aggregate_type = "config_version";
    event.aggregate_id = std::string{aggregate_id};
    event.subject = std::string{CACHE_INVALIDATE_SUBJECT};
    event.payload_proto_type = std::string{CACHE_INVALIDATE_PROTO_TYPE};
    event.payload_bytes = encode_cache_invalidate_event(cache_namespace, {});
    event.request_id = std::string{request_id};
    event.traceparent = std::string{traceparent};
    if (auto enqueued = cms::db::OutboxStore::enqueue(tx, event); !enqueued.has_value()) {
      return std::unexpected(enqueued.error());
    }
  }
  return {};
}

}  // namespace

auto default_setting_registry() -> const std::vector<SettingSpec>& {
  static const std::vector<SettingSpec> registry{
      SettingSpec{.key = "api.maintenance_mode",
                  .tier = SettingTier::operator_tier,
                  .type = SettingType::boolean,
                  .hot_reloadable = true,
                  .allowed_values = {}},
      SettingSpec{.key = "api.rate_limit_rpm",
                  .tier = SettingTier::runtime,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 10,
                  .max_int = 60000,
                  .allowed_values = {}},
      SettingSpec{.key = "audit.checkpoint_interval_minutes",
                  .tier = SettingTier::security,
                  .type = SettingType::integer,
                  .hot_reloadable = false,
                  .min_int = 5,
                  .max_int = 1440,
                  .allowed_values = {}},
      SettingSpec{.key = "auth.max_failed_logins",
                  .tier = SettingTier::security,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 3,
                  .max_int = 20,
                  .allowed_values = {}},
      SettingSpec{.key = "auth.registration_enabled",
                  .tier = SettingTier::operator_tier,
                  .type = SettingType::boolean,
                  .hot_reloadable = true,
                  .allowed_values = {}},
      SettingSpec{.key = "auth.require_email_verification",
                  .tier = SettingTier::security,
                  .type = SettingType::boolean,
                  .hot_reloadable = true,
                  .allowed_values = {}},
      SettingSpec{.key = "auth.session_ttl_seconds",
                  .tier = SettingTier::security,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 300,
                  .max_int = 604800,
                  .allowed_values = {}},
      SettingSpec{.key = "auth.step_up_ttl_seconds",
                  .tier = SettingTier::security,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 60,
                  .max_int = 3600,
                  .allowed_values = {}},
      SettingSpec{.key = "judge.max_memory_limit_mb",
                  .tier = SettingTier::runtime,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 16,
                  .max_int = 4096,
                  .allowed_values = {}},
      SettingSpec{.key = "judge.max_submission_bytes",
                  .tier = SettingTier::runtime,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 1024,
                  .max_int = 1048576,
                  .allowed_values = {}},
      SettingSpec{.key = "judge.max_time_limit_ms",
                  .tier = SettingTier::runtime,
                  .type = SettingType::integer,
                  .hot_reloadable = true,
                  .min_int = 100,
                  .max_int = 60000,
                  .allowed_values = {}},
      SettingSpec{.key = "judge.worker_concurrency",
                  .tier = SettingTier::runtime,
                  .type = SettingType::integer,
                  .hot_reloadable = false,
                  .min_int = 1,
                  .max_int = 128,
                  .allowed_values = {}},
      SettingSpec{.key = "site.default_locale",
                  .tier = SettingTier::operator_tier,
                  .type = SettingType::text,
                  .hot_reloadable = true,
                  .max_text_length = 8,
                  .allowed_values = {"en", "th"}},
      SettingSpec{.key = "site.display_name",
                  .tier = SettingTier::operator_tier,
                  .type = SettingType::text,
                  .hot_reloadable = true,
                  .max_text_length = 128,
                  .allowed_values = {}},
  };
  return registry;
}

auto validate_config_snapshot(std::string_view desired_config_json,
                              const std::vector<SettingSpec>& registry)
    -> Result<ValidatedConfigSnapshot> {
  auto parsed = detail::parse_json_strict(desired_config_json);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (!parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "configuration snapshot must be a JSON object"));
  }
  for (const auto& [key, value] : parsed->as_object()) {
    if (cms::obs::is_redacted_key(key)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument,
                      "forbidden secret key in plain configuration snapshot: " + key));
    }
    const auto* spec = find_spec(registry, key);
    if (spec == nullptr) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unknown configuration key: " + key));
    }
    auto ok = validate_setting_value(*spec, value);
    if (!ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  std::string canonical = detail::to_canonical_json(*parsed);
  std::string digest = cms::store::sha256_hex(canonical);
  return ValidatedConfigSnapshot{
      .canonical_json = std::move(canonical),
      .digest_sha256 = std::move(digest),
  };
}

auto expand_snapshot_settings(std::string_view snapshot_json,
                              const std::vector<SettingSpec>& registry)
    -> Result<std::vector<SnapshotSettingValue>> {
  auto parsed = detail::parse_json_strict(snapshot_json);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (!parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "stored configuration snapshot is not a JSON object"));
  }
  std::vector<SnapshotSettingValue> settings;
  settings.reserve(parsed->as_object().size());
  for (const auto& [key, value] : parsed->as_object()) {
    const auto* spec = find_spec(registry, key);
    if (spec == nullptr) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "stored snapshot has unknown setting key: " + key));
    }
    if (auto valid = validate_setting_value(*spec, value); !valid.has_value()) {
      return std::unexpected(Error::make(
          ErrorCode::internal, "stored snapshot setting '" + key + "' is invalid: " +
                                   valid.error().message));
    }
    settings.push_back(SnapshotSettingValue{
        .key = key,
        .value_json = detail::to_canonical_json(value),
        .tier = spec->tier,
        .hot_reloadable = spec->hot_reloadable,
    });
  }
  return settings;
}

auto compute_config_diff(std::string_view base_json, std::string_view desired_json,
                         const std::vector<SettingSpec>& registry)
    -> Result<std::vector<ConfigDiffEntry>> {
  auto base_parsed = detail::parse_json_strict(base_json);
  if (!base_parsed.has_value() || !base_parsed->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "base configuration must be a valid JSON object"));
  }
  auto desired_parsed = detail::parse_json_strict(desired_json);
  if (!desired_parsed.has_value() || !desired_parsed->is_object()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "desired configuration must be a valid JSON object"));
  }

  const auto& base_obj = base_parsed->as_object();
  const auto& desired_obj = desired_parsed->as_object();
  std::set<std::string> all_keys;
  for (const auto& [k, unused_val] : base_obj) {
    all_keys.insert(k);
  }
  for (const auto& [k, unused_val] : desired_obj) {
    all_keys.insert(k);
  }

  std::vector<ConfigDiffEntry> diffs;
  for (const auto& key : all_keys) {
    const auto base_it = base_obj.find(key);
    const auto desired_it = desired_obj.find(key);
    const auto* spec = find_spec(registry, key);
    const bool requires_restart = spec != nullptr && !spec->hot_reloadable;

    if (base_it == base_obj.end() && desired_it != desired_obj.end()) {
      diffs.push_back(ConfigDiffEntry{
          .key = key,
          .kind = "added",
          .old_value_json = "",
          .new_value_json = detail::to_canonical_json(desired_it->second),
          .requires_restart = requires_restart,
      });
    } else if (base_it != base_obj.end() && desired_it == desired_obj.end()) {
      diffs.push_back(ConfigDiffEntry{
          .key = key,
          .kind = "removed",
          .old_value_json = detail::to_canonical_json(base_it->second),
          .new_value_json = "",
          .requires_restart = requires_restart,
      });
    } else if (base_it != base_obj.end() && desired_it != desired_obj.end()) {
      std::string old_json = detail::to_canonical_json(base_it->second);
      std::string new_json = detail::to_canonical_json(desired_it->second);
      if (old_json != new_json) {
        diffs.push_back(ConfigDiffEntry{
            .key = key,
            .kind = "changed",
            .old_value_json = std::move(old_json),
            .new_value_json = std::move(new_json),
            .requires_restart = requires_restart,
        });
      }
    }
  }
  return diffs;
}

auto serialize_config_diff_json(const std::vector<ConfigDiffEntry>& diffs) -> std::string {
  detail::JsonArray arr;
  arr.reserve(diffs.size());
  for (const auto& entry : diffs) {
    detail::JsonObject obj;
    obj.emplace("key", detail::JsonValue{entry.key});
    obj.emplace("kind", detail::JsonValue{entry.kind});
    obj.emplace("new_value_json", detail::JsonValue{entry.new_value_json});
    obj.emplace("old_value_json", detail::JsonValue{entry.old_value_json});
    obj.emplace("requires_restart", detail::JsonValue{entry.requires_restart});
    arr.push_back(detail::JsonValue{std::move(obj)});
  }
  return detail::to_canonical_json(detail::JsonValue{std::move(arr)});
}

auto compute_plan_digest(std::int64_t base_version, std::string_view canonical_desired_json,
                         std::string_view canonical_diff_json) -> std::string {
  std::string payload;
  payload.reserve(32 + canonical_desired_json.size() + canonical_diff_json.size());
  payload.append(std::to_string(base_version));
  payload.push_back('|');
  payload.append(canonical_desired_json);
  payload.push_back('|');
  payload.append(canonical_diff_json);
  return cms::store::sha256_hex(payload);
}

auto encode_control_snapshot_event(std::int64_t active_version,
                                   std::string_view snapshot_digest_sha256,
                                   const std::vector<std::string>& changed_keys, bool rollback)
    -> std::vector<std::byte> {
  std::vector<std::byte> out;
  append_proto_int64(out, 1, active_version);
  append_proto_string(out, 2, snapshot_digest_sha256);
  for (const auto& key : changed_keys) {
    append_proto_string(out, 3, key);
  }
  append_proto_bool(out, 4, rollback);
  return out;
}

auto encode_cache_invalidate_event(std::string_view cache_namespace,
                                   std::span<const std::string> keys) -> std::vector<std::byte> {
  std::vector<std::byte> out;
  append_proto_string(out, 1, cache_namespace);
  for (const auto& key : keys) {
    append_proto_string(out, 2, key);
  }
  return out;
}

ConfigStore::ConfigStore(std::shared_ptr<cms::db::PgPool> app_pool,
                         std::vector<SettingSpec> registry)
    : app_pool_(std::move(app_pool)), registry_(std::move(registry)) {}

auto ConfigStore::ensure_initial_version(const cms::authz::ActorContext& actor,
                                         std::string_view initial_config_json,
                                         std::string_view reason) -> Result<ActiveConfigSnapshot> {
  if (auto auth = check_settings_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (detail::trim_ascii(reason).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "reason must be non-empty"));
  }
  auto validated = validate_config_snapshot(initial_config_json, registry_);
  if (!validated.has_value()) {
    return std::unexpected(validated.error());
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = acquire_config_lock(*tx); !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  auto existing = load_active_version_in_tx(*tx);
  if (!existing.has_value()) {
    return std::unexpected(existing.error());
  }
  if (existing->has_value()) {
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return std::move(**existing);
  }

  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);
  const std::array<cms::db::PgParam, 6> insert_params{
      cms::db::PgParam::int64(1),
      cms::db::PgParam::text(validated->canonical_json),
      cms::db::PgParam::text(validated->digest_sha256),
      cms::db::PgParam::text(actor_kind),
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(reason),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO config_versions ("
      "  version, snapshot_json, snapshot_digest_sha256, applied_by_kind, applied_by_id, reason"
      ") VALUES ($1::bigint, $2::jsonb, $3, $4, $5, $6) RETURNING applied_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const std::string applied_at{inserted->text(0, 0)};

  const std::array<cms::db::PgParam, 1> ptr_params{cms::db::PgParam::int64(1)};
  auto ptr = tx->exec_params(
      "INSERT INTO active_config_pointer (singleton, active_version) VALUES (true, $1::bigint)",
      ptr_params);
  if (!ptr.has_value()) {
    return std::unexpected(ptr.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return ActiveConfigSnapshot{
      .version = 1,
      .snapshot_json = std::move(validated->canonical_json),
      .snapshot_digest_sha256 = std::move(validated->digest_sha256),
      .rolled_back_from_version = std::nullopt,
      .applied_at = applied_at,
  };
}

auto ConfigStore::get_active_snapshot() const -> Result<ActiveConfigSnapshot> {
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto res = conn->exec_params(
      "SELECT v.version::text, v.snapshot_json::text, v.snapshot_digest_sha256,"
      "       v.rolled_back_from_version::text, v.applied_at::text"
      "  FROM active_config_pointer p"
      "  JOIN config_versions v ON v.version = p.active_version"
      " WHERE p.singleton = true",
      {});
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "no active configuration version"));
  }
  auto version = parse_int64_exact(res->text(0, 0));
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  ActiveConfigSnapshot snap;
  snap.version = *version;
  snap.snapshot_json = std::string{res->text(0, 1)};
  snap.snapshot_digest_sha256 = std::string{res->text(0, 2)};
  if (!res->is_null(0, 3)) {
    auto prev = parse_int64_exact(res->text(0, 3));
    if (!prev.has_value()) {
      return std::unexpected(prev.error());
    }
    snap.rolled_back_from_version = *prev;
  }
  snap.applied_at = std::string{res->text(0, 4)};
  return snap;
}

auto ConfigStore::plan_config(const cms::authz::ActorContext& actor,
                              std::string_view desired_config_json, std::string_view summary,
                              const ConfigCallContext& context) -> Result<ConfigPlan> {
  if (auto auth = check_settings_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (detail::trim_ascii(summary).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "summary must be non-empty"));
  }
  auto validated = validate_config_snapshot(desired_config_json, registry_);
  if (!validated.has_value()) {
    return std::unexpected(validated.error());
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = acquire_config_lock(*tx); !locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::string caller = resolve_caller_service(actor, context);
  auto replayed = detail::load_idempotency_response(*tx, caller, "PlanConfig", context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto existing_plan = load_plan_in_tx(*tx, **replayed, false);
    if (!existing_plan.has_value()) {
      return std::unexpected(existing_plan.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return existing_plan;
  }

  auto active = load_active_version_in_tx(*tx);
  if (!active.has_value()) {
    return std::unexpected(active.error());
  }
  if (!active->has_value()) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "no active configuration version to plan against"));
  }

  auto diffs = compute_config_diff((*active)->snapshot_json, validated->canonical_json, registry_);
  if (!diffs.has_value()) {
    return std::unexpected(diffs.error());
  }
  const std::string diff_json = serialize_config_diff_json(*diffs);
  const std::string plan_digest =
      compute_plan_digest((*active)->version, validated->canonical_json, diff_json);
  const std::string plan_id = detail::generate_request_id();
  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);

  const std::array<cms::db::PgParam, 9> params{
      cms::db::PgParam::text(plan_id),
      cms::db::PgParam::int64((*active)->version),
      cms::db::PgParam::text(validated->canonical_json),
      cms::db::PgParam::text(diff_json),
      cms::db::PgParam::text(plan_digest),
      cms::db::PgParam::text(summary),
      cms::db::PgParam::text("planned"),
      cms::db::PgParam::text(actor_kind),
      cms::db::PgParam::text(actor.principal_id),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO config_plans ("
      "  id, base_version, desired_config_json, diff_json, plan_digest_sha256,"
      "  summary, status, created_by_kind, created_by_id"
      ") VALUES ($1::uuid, $2::bigint, $3::jsonb, $4::jsonb, $5, $6, $7, $8, $9)",
      params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  if (auto saved = detail::store_idempotency_response(*tx, caller, "PlanConfig", context.idempotency_key,
                                         plan_id);
      !saved.has_value()) {
    return std::unexpected(saved.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }

  return ConfigPlan{
      .plan_id = plan_id,
      .base_version = (*active)->version,
      .desired_config_json = std::move(validated->canonical_json),
      .diff_json = diff_json,
      .diffs = std::move(*diffs),
      .plan_digest_sha256 = plan_digest,
      .summary = std::string{summary},
      .status = "planned",
      .applied_version = std::nullopt,
  };
}

auto ConfigStore::diff_versions(std::int64_t from_version, std::int64_t to_version) const
    -> Result<std::vector<ConfigDiffEntry>> {
  if (from_version <= 0 || to_version <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "from_version and to_version must be > 0"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }
  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto from_snap = load_version_in_tx(*tx, from_version);
  if (!from_snap.has_value()) {
    return std::unexpected(from_snap.error());
  }
  auto to_snap = load_version_in_tx(*tx, to_version);
  if (!to_snap.has_value()) {
    return std::unexpected(to_snap.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return compute_config_diff(from_snap->snapshot_json, to_snap->snapshot_json, registry_);
}

auto ConfigStore::apply_config(const cms::authz::ActorContext& actor, std::string_view plan_id,
                               std::string_view expected_plan_digest_sha256,
                               const ConfigCallContext& context) -> Result<ApplyConfigResult> {
  if (auto auth = check_settings_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (detail::trim_ascii(plan_id).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "plan_id must be non-empty"));
  }
  if (detail::trim_ascii(expected_plan_digest_sha256).empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected_plan_digest_sha256 must be non-empty"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = acquire_config_lock(*tx); !locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::string caller = resolve_caller_service(actor, context);
  auto replayed = detail::load_idempotency_response(*tx, caller, "ApplyConfig", context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto ver = parse_int64_exact(**replayed);
    if (!ver.has_value()) {
      return std::unexpected(ver.error());
    }
    auto snap = load_version_in_tx(*tx, *ver);
    if (!snap.has_value()) {
      return std::unexpected(snap.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return ApplyConfigResult{
        .active_version = snap->version,
        .snapshot_digest_sha256 = std::move(snap->snapshot_digest_sha256),
        .applied_at = std::move(snap->applied_at),
        .replayed = true,
    };
  }

  auto plan = load_plan_in_tx(*tx, plan_id, true);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  if (plan->plan_digest_sha256 != expected_plan_digest_sha256) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "plan digest does not match expected_plan_digest_sha256"));
  }
  if (plan->status != "planned") {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "config plan is not in 'planned' status: " + plan->status));
  }

  auto active = load_active_version_in_tx(*tx);
  if (!active.has_value()) {
    return std::unexpected(active.error());
  }
  if (!active->has_value()) {
    return std::unexpected(Error::make(ErrorCode::not_found, "no active configuration version"));
  }
  if (plan->base_version != (*active)->version) {
    return std::unexpected(Error::make(
        ErrorCode::conflict,
        "stale plan base_version " + std::to_string(plan->base_version) +
            " does not match active_version " + std::to_string((*active)->version)));
  }

  auto validated = validate_config_snapshot(plan->desired_config_json, registry_);
  if (!validated.has_value()) {
    return std::unexpected(validated.error());
  }
  auto diffs = compute_config_diff((*active)->snapshot_json, validated->canonical_json, registry_);
  if (!diffs.has_value()) {
    return std::unexpected(diffs.error());
  }

  const std::int64_t next_version = (*active)->version + 1;
  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);
  const std::array<cms::db::PgParam, 6> insert_params{
      cms::db::PgParam::int64(next_version),
      cms::db::PgParam::text(validated->canonical_json),
      cms::db::PgParam::text(validated->digest_sha256),
      cms::db::PgParam::text(actor_kind),
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(plan->summary),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO config_versions ("
      "  version, snapshot_json, snapshot_digest_sha256, applied_by_kind, applied_by_id, reason"
      ") VALUES ($1::bigint, $2::jsonb, $3, $4, $5, $6) RETURNING applied_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const std::string applied_at{inserted->text(0, 0)};

  const std::array<cms::db::PgParam, 1> ptr_params{cms::db::PgParam::int64(next_version)};
  auto ptr_updated = tx->exec_params(
      "UPDATE active_config_pointer SET active_version = $1::bigint, updated_at = now()"
      " WHERE singleton = true",
      ptr_params);
  if (!ptr_updated.has_value()) {
    return std::unexpected(ptr_updated.error());
  }

  const std::array<cms::db::PgParam, 2> plan_params{
      cms::db::PgParam::text(plan->plan_id),
      cms::db::PgParam::int64(next_version),
  };
  auto plan_updated = tx->exec_params(
      "UPDATE config_plans SET status = 'applied', applied_version = $2::bigint, applied_at = now()"
      " WHERE id = $1::uuid",
      plan_params);
  if (!plan_updated.has_value()) {
    return std::unexpected(plan_updated.error());
  }

  const std::array<cms::db::PgParam, 2> supersede_params{
      cms::db::PgParam::text(plan->plan_id),
      cms::db::PgParam::int64((*active)->version),
  };
  auto superseded = tx->exec_params(
      "UPDATE config_plans SET status = 'superseded'"
      " WHERE status = 'planned' AND base_version = $2::bigint AND id <> $1::uuid",
      supersede_params);
  if (!superseded.has_value()) {
    return std::unexpected(superseded.error());
  }

  const auto keys = changed_keys_of(*diffs);
  cms::db::OutboxRecord event;
  event.aggregate_type = "config_version";
  event.aggregate_id = std::to_string(next_version);
  event.subject = std::string{SNAPSHOT_UPDATED_SUBJECT};
  event.payload_proto_type = std::string{CONTROL_SNAPSHOT_PROTO_TYPE};
  event.payload_bytes =
      encode_control_snapshot_event(next_version, validated->digest_sha256, keys, false);
  event.request_id = context.request_id;
  event.traceparent = context.traceparent;
  if (auto enqueued = cms::db::OutboxStore::enqueue(*tx, event); !enqueued.has_value()) {
    return std::unexpected(enqueued.error());
  }
  if (auto invalidated = enqueue_cache_invalidation_events(*tx, std::to_string(next_version),
                                                            context.request_id,
                                                            context.traceparent);
      !invalidated.has_value()) {
    return std::unexpected(invalidated.error());
  }

  if (auto saved = detail::store_idempotency_response(*tx, caller, "ApplyConfig", context.idempotency_key,
                                         std::to_string(next_version));
      !saved.has_value()) {
    return std::unexpected(saved.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }

  return ApplyConfigResult{
      .active_version = next_version,
      .snapshot_digest_sha256 = std::move(validated->digest_sha256),
      .applied_at = applied_at,
      .replayed = false,
  };
}

auto ConfigStore::rollback_config(const cms::authz::ActorContext& actor,
                                  std::int64_t target_version, std::string_view reason,
                                  const ConfigCallContext& context)
    -> Result<RollbackConfigResult> {
  if (auto auth = check_settings_write(actor); !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (target_version <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "target_version must be > 0"));
  }
  if (detail::trim_ascii(reason).empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "reason must be non-empty"));
  }
  if (!app_pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "config app pool is null"));
  }

  auto conn = app_pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = acquire_config_lock(*tx); !locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::string caller = resolve_caller_service(actor, context);
  auto replayed = detail::load_idempotency_response(*tx, caller, "RollbackConfig", context.idempotency_key);
  if (!replayed.has_value()) {
    return std::unexpected(replayed.error());
  }
  if (replayed->has_value()) {
    auto ver = parse_int64_exact(**replayed);
    if (!ver.has_value()) {
      return std::unexpected(ver.error());
    }
    auto snap = load_version_in_tx(*tx, *ver);
    if (!snap.has_value()) {
      return std::unexpected(snap.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return RollbackConfigResult{
        .active_version = snap->version,
        .rolled_back_from_version = snap->rolled_back_from_version.value_or(0),
        .snapshot_digest_sha256 = std::move(snap->snapshot_digest_sha256),
        .applied_at = std::move(snap->applied_at),
        .replayed = true,
    };
  }

  auto active = load_active_version_in_tx(*tx);
  if (!active.has_value()) {
    return std::unexpected(active.error());
  }
  if (!active->has_value()) {
    return std::unexpected(Error::make(ErrorCode::not_found, "no active configuration version"));
  }
  if (target_version == (*active)->version) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "target_version must differ from active_version"));
  }
  auto target = load_version_in_tx(*tx, target_version);
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }

  auto validated = validate_config_snapshot(target->snapshot_json, registry_);
  if (!validated.has_value()) {
    return std::unexpected(validated.error());
  }
  auto diffs = compute_config_diff((*active)->snapshot_json, validated->canonical_json, registry_);
  if (!diffs.has_value()) {
    return std::unexpected(diffs.error());
  }

  const std::int64_t next_version = (*active)->version + 1;
  const std::int64_t from_version = (*active)->version;
  const std::string_view actor_kind = cms::authz::actor_kind_to_string(actor.kind);
  const std::array<cms::db::PgParam, 7> insert_params{
      cms::db::PgParam::int64(next_version),
      cms::db::PgParam::text(validated->canonical_json),
      cms::db::PgParam::text(validated->digest_sha256),
      cms::db::PgParam::text(actor_kind),
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(reason),
      cms::db::PgParam::int64(from_version),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO config_versions ("
      "  version, snapshot_json, snapshot_digest_sha256, applied_by_kind, applied_by_id,"
      "  reason, rolled_back_from_version"
      ") VALUES ($1::bigint, $2::jsonb, $3, $4, $5, $6, $7::bigint) RETURNING applied_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const std::string applied_at{inserted->text(0, 0)};

  const std::array<cms::db::PgParam, 1> ptr_params{cms::db::PgParam::int64(next_version)};
  auto ptr_updated = tx->exec_params(
      "UPDATE active_config_pointer SET active_version = $1::bigint, updated_at = now()"
      " WHERE singleton = true",
      ptr_params);
  if (!ptr_updated.has_value()) {
    return std::unexpected(ptr_updated.error());
  }

  const std::array<cms::db::PgParam, 1> sup_params{cms::db::PgParam::int64(from_version)};
  auto superseded = tx->exec_params(
      "UPDATE config_plans SET status = 'superseded'"
      " WHERE status = 'planned' AND base_version = $1::bigint",
      sup_params);
  if (!superseded.has_value()) {
    return std::unexpected(superseded.error());
  }

  const auto keys = changed_keys_of(*diffs);
  cms::db::OutboxRecord event;
  event.aggregate_type = "config_version";
  event.aggregate_id = std::to_string(next_version);
  event.subject = std::string{SNAPSHOT_UPDATED_SUBJECT};
  event.payload_proto_type = std::string{CONTROL_SNAPSHOT_PROTO_TYPE};
  event.payload_bytes =
      encode_control_snapshot_event(next_version, validated->digest_sha256, keys, true);
  event.request_id = context.request_id;
  event.traceparent = context.traceparent;
  if (auto enqueued = cms::db::OutboxStore::enqueue(*tx, event); !enqueued.has_value()) {
    return std::unexpected(enqueued.error());
  }
  if (auto invalidated = enqueue_cache_invalidation_events(*tx, std::to_string(next_version),
                                                            context.request_id,
                                                            context.traceparent);
      !invalidated.has_value()) {
    return std::unexpected(invalidated.error());
  }

  if (auto saved = detail::store_idempotency_response(*tx, caller, "RollbackConfig", context.idempotency_key,
                                         std::to_string(next_version));
      !saved.has_value()) {
    return std::unexpected(saved.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }

  return RollbackConfigResult{
      .active_version = next_version,
      .rolled_back_from_version = from_version,
      .snapshot_digest_sha256 = std::move(validated->digest_sha256),
      .applied_at = applied_at,
      .replayed = false,
  };
}

}  // namespace cms::control
