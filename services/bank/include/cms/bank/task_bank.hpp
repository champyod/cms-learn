#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::bank {

inline constexpr std::string_view TASK_PUBLISHED_SUBJECT = "cms.domain.bank.task_published";
inline constexpr std::string_view TASK_PUBLISHED_PROTO_TYPE = "cms.v1.TaskPublishedEvent";

/// @brief Controlled topic row in `topics`.
struct TopicRecord {
  std::string id;
  std::string label_en;
  std::string label_th;
};

/// @brief Track stage row in `track_stages`.
struct TrackStageRecord {
  std::string id;
  std::string track_id;
  std::string title_en;
  std::string title_th;
  std::vector<std::string> topic_ids;
  std::int32_t min_difficulty{800};
  std::int32_t max_difficulty{3500};
  std::int32_t sort_order{0};
};

/// @brief Track row with ordered child stages.
struct TrackRecord {
  std::string id;
  std::string title_en;
  std::string title_th;
  std::int32_t sort_order{0};
  std::vector<TrackStageRecord> stages;
};

/// @brief Localized title and sanitized statement HTML stored in `task_revision_translations`.
struct TaskTranslationRecord {
  std::string locale_tag;
  std::string title;
  std::string statement_html;
};

/// @brief Localized title and raw Markdown input for a draft revision translation.
struct TaskTranslationInput {
  std::string locale_tag;
  std::string title;
  std::string statement_markdown;
};

/// @brief Full revision snapshot stored in `task_revisions`.
struct TaskRevision {
  std::string task_id;
  std::int32_t task_version{0};
  std::string ownership_mode;
  std::optional<std::string> git_commit_sha;
  std::string origin;
  std::string task_kind;
  std::string checker_kind;
  std::string status;
  std::string certification_outcome;
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t points{100};
  std::vector<std::string> allowed_languages;
  std::string subtasks_json{"[]"};
  std::string statement_en_html;
  std::string statement_th_html;
  std::string examples_json{"[]"};
  std::string starter_source;
  std::string archive_bucket;
  std::string archive_key;
  std::string archive_sha256;
  std::int64_t archive_size_bytes{0};
  std::string content_hash_sha256;
  std::optional<std::string> approved_by_principal_id;
  std::optional<std::string> approved_at;
  std::optional<std::string> published_at;
  std::string created_at;
  std::vector<TaskTranslationRecord> translations;
};

/// @brief Summary row returned by `list_visible_tasks`.
struct TaskSummary {
  std::string task_id;
  std::int32_t task_version{0};
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::string task_kind;
  std::string ownership_mode;
  std::string status;
  std::string certification_outcome;
  std::int32_t points{0};
  bool is_solved{false};
  std::map<std::string, std::string> titles;
};

/// @brief Input for importing a `git_managed` task revision.
struct ImportGitTaskInput {
  std::string idempotency_key{};
  std::string task_id;
  std::string git_commit_sha;
  std::string origin{"imported"};
  std::string task_kind{"batch"};
  std::string checker_kind{"token"};
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t points{100};
  std::vector<std::string> allowed_languages;
  std::string subtasks_json{"[]"};
  std::string statement_en_markdown;
  std::string statement_th_markdown;
  std::string examples_json{"[]"};
  std::string starter_source{};
  std::string archive_bucket;
  std::string archive_key;
  std::string archive_sha256;
  std::int64_t archive_size_bytes{0};
  std::string content_hash_sha256;
  bool force_override_platform{false};
};

/// @brief Result of `import_git_task`.
struct ImportGitTaskResult {
  std::string task_id;
  std::int32_t task_version{0};
  bool unchanged{false};
};

/// @brief Input for creating a new `platform_managed` draft revision.
struct DraftRevisionInput {
  std::string idempotency_key{};
  std::string task_id;
  std::string origin{"original"};
  std::string task_kind{"batch"};
  std::string checker_kind{"token"};
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t points{100};
  std::vector<std::string> allowed_languages;
  std::string subtasks_json{"[]"};
  std::string statement_en_markdown;
  std::string statement_th_markdown;
  std::string examples_json{"[]"};
  std::string starter_source{};
  std::string archive_bucket;
  std::string archive_key;
  std::string archive_sha256;
  std::int64_t archive_size_bytes{0};
  std::string content_hash_sha256;
  std::vector<TaskTranslationInput> translations;
};

/// @brief Input for recording judge or generator certification evidence.
struct RecordCertificationInput {
  std::string task_id;
  std::int32_t task_version{0};
  std::string outcome;
  std::string commit_id;
  std::string judge_run_id;
  std::string checks_json;
  std::string evidence_json;
  std::string idempotency_key{};
};

/// @brief Result of `record_certification`.
struct RecordCertificationResult {
  std::string certification_id;
  std::string outcome;
};

/// @brief Result of `approve_task`.
struct ApproveTaskResult {
  bool approved{false};
  std::string approved_at;
};

/// @brief Result of `publish_task`.
struct PublishTaskResult {
  std::string status;
  std::string published_at;
  std::string outbox_event_id;
};

/// @brief Input for creating or updating a task visibility grant or explicit deny.
struct VisibilityGrantInput {
  std::string task_id;
  std::string scope_kind;
  std::string scope_id;
  bool allow{true};
  std::string idempotency_key{};
};

/// @brief Access decision returned by `check_task_access`.
struct TaskAccessResult {
  bool allowed{false};
  std::string reason;
};

/// @brief Filters and pagination parameters for `list_visible_tasks`.
struct ListVisibleTasksFilter {
  std::string track_id;
  std::string stage_id;
  std::vector<std::string> topic_ids;
  std::int32_t min_difficulty{0};
  std::int32_t max_difficulty{0};
  std::string search;
  std::string status;
  std::vector<std::string> classroom_ids;
  std::string principal_id;
  std::int32_t page_size{50};
  std::int32_t offset{0};
  std::string locale_tag{};
};

/// @brief Validates a BCP-47 content locale tag (`^[a-z]{2,3}(-[A-Za-z0-9]{2,8})*$`, length <= 64).
/// @param locale_tag Candidate locale tag.
/// @return True when well-formed.
[[nodiscard]] auto is_valid_locale_tag(std::string_view locale_tag) noexcept -> bool;

/// @brief One page of visible task summaries with the total matched count.
struct TaskListPage {
  std::vector<TaskSummary> tasks;
  std::int64_t total{0};
};

/// @brief Encodes a `cms.v1.TaskPublishedEvent` protobuf wire payload.
/// @param task_id Task identifier.
/// @param task_version Revision number.
/// @param ownership_mode `git_managed` or `platform_managed`.
/// @param content_hash_sha256 64-hex SHA-256 content hash.
/// @param published_epoch_seconds UTC epoch seconds when published.
/// @return Serialized protobuf bytes.
[[nodiscard]] auto encode_task_published_event(std::string_view task_id,
                                               std::int32_t task_version,
                                               std::string_view ownership_mode,
                                               std::string_view content_hash_sha256,
                                               std::int64_t published_epoch_seconds)
    -> std::vector<std::byte>;

/// @brief PostgreSQL-backed task bank service enforcing Wave 0 bounds, certification and visibility.
class TaskBankService {
 public:
  /// @brief Constructs a service over @p pool.
  /// @param pool Shared connection pool connected as `cms_bank_app`.
  explicit TaskBankService(std::shared_ptr<cms::db::PgPool> pool);

  /// @brief Inserts or updates one controlled topic row.
  /// @param topic Topic metadata.
  /// @return Success or validation/database error.
  [[nodiscard]] auto upsert_topic(const cms::authz::ActorContext& actor, const TopicRecord& topic)
      -> Result<void>;

  /// @brief Inserts or updates one track row.
  /// @param track Track metadata.
  /// @return Success or validation/database error.
  [[nodiscard]] auto upsert_track(const cms::authz::ActorContext& actor, const TrackRecord& track)
      -> Result<void>;

  /// @brief Inserts or updates one track stage row.
  /// @param stage Track stage metadata.
  /// @return Success or validation/database error.
  [[nodiscard]] auto upsert_track_stage(const cms::authz::ActorContext& actor,
                                        const TrackStageRecord& stage) -> Result<void>;

  /// @brief Lists all tracks with ordered child stages.
  /// @return Ordered tracks.
  [[nodiscard]] auto list_tracks() -> Result<std::vector<TrackRecord>>;

  /// @brief Imports a `git_managed` task revision, returning `unchanged = true` on hash match.
  /// @param actor Authenticated actor (must hold `content:write`).
  /// @param input Task manifest and raw Markdown statements.
  /// @return Imported version and unchanged flag.
  [[nodiscard]] auto import_git_task(const cms::authz::ActorContext& actor,
                                     const ImportGitTaskInput& input)
      -> Result<ImportGitTaskResult>;

  /// @brief Creates the next `platform_managed` draft revision with validated bounds and sanitized HTML.
  /// @param actor Authenticated actor (must hold `content:write`).
  /// @param input Draft revision fields and raw Markdown statements.
  /// @return Stored task revision.
  [[nodiscard]] auto upsert_draft_revision(const cms::authz::ActorContext& actor,
                                           const DraftRevisionInput& input)
      -> Result<TaskRevision>;

  /// @brief Records certification evidence; restricted strictly to `judge` or `generator` service actors.
  /// @param actor Authenticated actor checked via `cms::authz::can_certify_task`.
  /// @param input Certification outcome, commit, judge run ID, checks array and evidence object.
  /// @return Certification record ID and stored outcome.
  [[nodiscard]] auto record_certification(const cms::authz::ActorContext& actor,
                                          const RecordCertificationInput& input)
      -> Result<RecordCertificationResult>;

  /// @brief Approves a certified task revision for publishing.
  /// @param actor Authenticated actor (must hold `content:publish` and UUID principal_id).
  /// @param task_id Task identifier.
  /// @param task_version Revision number.
  /// @return Approval flag and timestamp.
  [[nodiscard]] auto approve_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                                  std::int32_t task_version,
                                  std::string_view idempotency_key = "")
      -> Result<ApproveTaskResult>;

  /// @brief Publishes a verified task revision and atomically enqueues `cms.v1.TaskPublishedEvent`.
  /// @param actor Authenticated actor (must hold `content:publish`).
  /// @param task_id Task identifier.
  /// @param task_version Revision number.
  /// @param request_id Optional correlation request ID propagated to the outbox row.
  /// @param traceparent Optional W3C traceparent propagated to the outbox row.
  /// @return Status, published timestamp and outbox row ID.
  [[nodiscard]] auto publish_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                                  std::int32_t task_version, std::string_view request_id = "",
                                  std::string_view traceparent = "",
                                  std::string_view idempotency_key = "")
      -> Result<PublishTaskResult>;

  /// @brief Upserts a visibility grant or explicit deny (`allow = false`) for @p input.task_id.
  /// @param actor Authenticated actor (must hold `content:write` and UUID principal_id).
  /// @param input Scope kind, scope ID and allow bit.
  /// @return Stored grant UUID text.
  [[nodiscard]] auto set_visibility_grant(const cms::authz::ActorContext& actor,
                                          const VisibilityGrantInput& input) -> Result<std::string>;

  /// @brief Evaluates PostgreSQL visibility grants for @p actor on @p task_id.
  /// @param actor Authenticated actor context.
  /// @param task_id Task identifier.
  /// @param classroom_ids Extra classroom IDs (falls back to `actor.classroom_memberships` if empty).
  /// @return Allow decision and diagnostic reason.
  [[nodiscard]] auto check_task_access(const cms::authz::ActorContext& actor,
                                       std::string_view task_id,
                                       std::span<const std::string> classroom_ids = {})
      -> Result<TaskAccessResult>;

  /// @brief Loads a single task revision if visible to @p actor.
  /// @param actor Authenticated actor context.
  /// @param task_id Task identifier.
  /// @param task_version Specific version, or 0 for latest revision.
  /// @param classroom_ids Optional classroom membership override.
  /// @return Revision or `permission_denied` / `not_found`.
  [[nodiscard]] auto get_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                              std::int32_t task_version = 0,
                              std::span<const std::string> classroom_ids = {})
      -> Result<TaskRevision>;

  /// @brief Lists latest task revisions visible to @p actor matching @p filter.
  /// @param actor Authenticated actor context.
  /// @param filter Optional track/stage/topic/difficulty/status filters and pagination.
  /// @return Visible task summaries.
  [[nodiscard]] auto list_visible_tasks(const cms::authz::ActorContext& actor,
                                        const ListVisibleTasksFilter& filter = {})
      -> Result<std::vector<TaskSummary>>;

  /// @brief Lists one page of visible tasks with the total count for @p filter.
  /// @param actor Authenticated actor context.
  /// @param filter Filters, pagination and optional principal for solved markers.
  /// @return Page of visible task summaries and total matched rows.
  [[nodiscard]] auto list_visible_tasks_page(const cms::authz::ActorContext& actor,
                                             const ListVisibleTasksFilter& filter = {})
      -> Result<TaskListPage>;

 private:
  std::shared_ptr<cms::db::PgPool> pool_;
};

}  // namespace cms::bank
