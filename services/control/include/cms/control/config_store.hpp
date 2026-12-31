#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/control/idempotency.hpp>
#include <cms/control/mutation_context.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::control {

inline constexpr std::string_view SNAPSHOT_UPDATED_SUBJECT = "cms.control.snapshot.updated";
inline constexpr std::string_view CONTROL_SNAPSHOT_PROTO_TYPE = "cms.v1.ControlSnapshotEvent";
inline constexpr std::string_view CACHE_INVALIDATE_SUBJECT = "cms.control.cache.invalidate";
inline constexpr std::string_view CACHE_INVALIDATE_PROTO_TYPE = "cms.v1.CacheInvalidateEvent";
inline constexpr std::int64_t DEFAULT_IDEMPOTENCY_TTL_HOURS = IDEMPOTENCY_TTL_HOURS;

/// @brief Tier classification for a registered runtime configuration key.
enum class SettingTier : std::uint8_t {
  operator_tier = 1,
  security = 2,
  runtime = 3,
};

/// @brief Expected scalar type of a registered configuration key.
enum class SettingType : std::uint8_t {
  boolean = 1,
  integer = 2,
  text = 3,
};

/// @brief Schema definition for one allowed plain configuration key.
struct SettingSpec {
  std::string_view key;
  SettingTier tier{SettingTier::operator_tier};
  SettingType type{SettingType::text};
  bool hot_reloadable{true};
  std::int64_t min_int{0};
  std::int64_t max_int{0};
  std::size_t max_text_length{128};
  std::vector<std::string_view> allowed_values;
};

/// @brief One structured diff entry between two validated configuration snapshots.
struct ConfigDiffEntry {
  std::string key;
  std::string kind;
  std::string old_value_json;
  std::string new_value_json;
  bool requires_restart{false};
};

/// @brief Result of planning a desired configuration change.
struct ConfigPlan {
  std::string plan_id;
  std::int64_t base_version{0};
  std::string desired_config_json;
  std::string diff_json;
  std::vector<ConfigDiffEntry> diffs;
  std::string plan_digest_sha256;
  std::string summary;
  std::string status;
  std::optional<std::int64_t> applied_version;
};

/// @brief Result of applying a planned configuration change.
struct ApplyConfigResult {
  std::int64_t active_version{0};
  std::string snapshot_digest_sha256;
  std::string applied_at;
  bool replayed{false};
};

/// @brief Result of rolling back active configuration to an earlier version.
struct RollbackConfigResult {
  std::int64_t active_version{0};
  std::int64_t rolled_back_from_version{0};
  std::string snapshot_digest_sha256;
  std::string applied_at;
  bool replayed{false};
};

/// @brief Immutable active configuration snapshot stored in `config_versions`.
struct ActiveConfigSnapshot {
  std::int64_t version{0};
  std::string snapshot_json;
  std::string snapshot_digest_sha256;
  std::optional<std::int64_t> rolled_back_from_version;
  std::string applied_at;
};

/// @brief Optional tracing and idempotency metadata passed on mutating config operations.
using ConfigCallContext = MutationCallContext;

/// @brief One validated setting expanded from an active snapshot with registry metadata.
struct SnapshotSettingValue {
  std::string key;
  std::string value_json;
  SettingTier tier{SettingTier::operator_tier};
  bool hot_reloadable{false};
};

/// @brief Result of validating and canonicalizing a raw configuration JSON string.
struct ValidatedConfigSnapshot {
  std::string canonical_json;
  std::string digest_sha256;
};

/// @brief Returns the built-in typed configuration key registry.
/// @return Read-only vector of supported setting specifications.
[[nodiscard]] auto default_setting_registry() -> const std::vector<SettingSpec>&;

/// @brief Validates a configuration JSON object against the typed registry and rejects secret keys.
/// @param desired_config_json Candidate JSON object text.
/// @param registry Allowed setting specifications.
/// @return Canonical sorted-key JSON and lowercase SHA-256 hex digest, or invalid_argument error.
[[nodiscard]] auto validate_config_snapshot(
    std::string_view desired_config_json,
    const std::vector<SettingSpec>& registry = default_setting_registry())
    -> Result<ValidatedConfigSnapshot>;

/// @brief Expands a stored snapshot JSON object into registry-annotated setting values.
/// @param snapshot_json Canonical configuration snapshot JSON object text.
/// @param registry Allowed setting specifications supplying tier and hot-reload metadata.
/// @return Settings ordered by key with canonical scalar JSON text, or invalid_argument error.
[[nodiscard]] auto expand_snapshot_settings(
    std::string_view snapshot_json,
    const std::vector<SettingSpec>& registry = default_setting_registry())
    -> Result<std::vector<SnapshotSettingValue>>;

/// @brief Computes deterministic sorted diff entries between two validated configuration JSON objects.
/// @param base_json Canonical or raw base configuration JSON object.
/// @param desired_json Canonical or raw desired configuration JSON object.
/// @param registry Allowed setting specifications used for restart classification.
/// @return Ordered diff entries (`added`, `changed`, `removed`) or invalid_argument error.
[[nodiscard]] auto compute_config_diff(
    std::string_view base_json, std::string_view desired_json,
    const std::vector<SettingSpec>& registry = default_setting_registry())
    -> Result<std::vector<ConfigDiffEntry>>;

/// @brief Serializes diff entries into canonical JSON array text.
/// @param diffs Diff entries to encode.
/// @return Canonical JSON array string.
[[nodiscard]] auto serialize_config_diff_json(const std::vector<ConfigDiffEntry>& diffs)
    -> std::string;

/// @brief Computes the SHA-256 plan digest binding base version, canonical desired snapshot, and diff.
/// @param base_version Active version the plan targets.
/// @param canonical_desired_json Canonical desired configuration JSON.
/// @param canonical_diff_json Canonical serialized diff array JSON.
/// @return 64-character lowercase SHA-256 hex digest.
[[nodiscard]] auto compute_plan_digest(std::int64_t base_version,
                                       std::string_view canonical_desired_json,
                                       std::string_view canonical_diff_json) -> std::string;

/// @brief Encodes a `cms.v1.ControlSnapshotEvent` protobuf wire payload for the outbox table.
/// @param active_version Resulting active configuration version.
/// @param snapshot_digest_sha256 SHA-256 digest of the active canonical snapshot.
/// @param changed_keys Keys added, changed, or removed.
/// @param rollback True when produced by rollback_config().
/// @return Serialized proto3 bytes.
[[nodiscard]] auto encode_control_snapshot_event(std::int64_t active_version,
                                                 std::string_view snapshot_digest_sha256,
                                                 const std::vector<std::string>& changed_keys,
                                                 bool rollback) -> std::vector<std::byte>;

/// @brief Encodes a `cms.v1.CacheInvalidateEvent` protobuf wire payload for the outbox table.
/// @param cache_namespace Cache namespace to invalidate (for example "bank" or "bank.task").
/// @param keys Keys to invalidate; empty means flush the namespace.
/// @return Serialized proto3 bytes.
[[nodiscard]] auto encode_cache_invalidate_event(std::string_view cache_namespace,
                                                 std::span<const std::string> keys)
    -> std::vector<std::byte>;

/// @brief Schema-validated desired-state Plan -> Diff -> Apply -> Rollback store over `cms_control`.
class ConfigStore {
 public:
  /// @brief Constructs a ConfigStore backed by the provided `cms_control_app` connection pool.
  /// @param app_pool Live PostgreSQL connection pool for `cms_control`.
  /// @param registry Typed configuration key registry used for validation and diffing.
  explicit ConfigStore(std::shared_ptr<cms::db::PgPool> app_pool,
                       std::vector<SettingSpec> registry = default_setting_registry());

  /// @brief Inserts version 1 and `active_config_pointer` only when no active configuration exists.
  /// @param actor Privileged actor holding `settings:write`.
  /// @param initial_config_json Initial JSON configuration object.
  /// @param reason Non-empty audit reason.
  /// @return Active snapshot (newly created or pre-existing).
  [[nodiscard]] auto ensure_initial_version(const cms::authz::ActorContext& actor,
                                            std::string_view initial_config_json,
                                            std::string_view reason)
      -> Result<ActiveConfigSnapshot>;

  /// @brief Loads the currently active configuration snapshot.
  /// @return Active snapshot or not_found if uninitialized.
  [[nodiscard]] auto get_active_snapshot() const -> Result<ActiveConfigSnapshot>;

  /// @brief Validates desired configuration, computes diff against active version, and stores a plan.
  /// @param actor Privileged actor holding `settings:write`.
  /// @param desired_config_json Desired configuration JSON object.
  /// @param summary Non-empty human-readable summary.
  /// @param context Optional idempotency and tracing context.
  /// @return Stored ConfigPlan with digest and structured diff.
  [[nodiscard]] auto plan_config(const cms::authz::ActorContext& actor,
                                 std::string_view desired_config_json, std::string_view summary,
                                 const ConfigCallContext& context = {}) -> Result<ConfigPlan>;

  /// @brief Computes structured diff between two persisted configuration versions.
  /// @param from_version Base version number (> 0).
  /// @param to_version Target version number (> 0).
  /// @return Ordered diff entries or not_found/invalid_argument error.
  [[nodiscard]] auto diff_versions(std::int64_t from_version, std::int64_t to_version) const
      -> Result<std::vector<ConfigDiffEntry>>;

  /// @brief Atomically applies a planned change if its base version matches the active version.
  /// @param actor Privileged actor holding `settings:write`.
  /// @param plan_id UUID of a stored `config_plans` row.
  /// @param expected_plan_digest_sha256 Optional SHA-256 digest checked against the stored plan.
  /// @param context Optional idempotency and tracing context.
  /// @return Applied version metadata, or conflict on stale base version or digest mismatch.
  [[nodiscard]] auto apply_config(const cms::authz::ActorContext& actor, std::string_view plan_id,
                                  std::string_view expected_plan_digest_sha256,
                                  const ConfigCallContext& context = {})
      -> Result<ApplyConfigResult>;

  /// @brief Atomically appends a new version restoring an earlier snapshot and emits an outbox event.
  /// @param actor Privileged actor holding `settings:write`.
  /// @param target_version Prior configuration version to restore.
  /// @param reason Non-empty rollback reason.
  /// @param context Optional idempotency and tracing context.
  /// @return Rollback result naming the new active version and previous version.
  [[nodiscard]] auto rollback_config(const cms::authz::ActorContext& actor,
                                     std::int64_t target_version, std::string_view reason,
                                     const ConfigCallContext& context = {})
      -> Result<RollbackConfigResult>;

 private:
  std::shared_ptr<cms::db::PgPool> app_pool_;
  std::vector<SettingSpec> registry_;
};

}  // namespace cms::control
