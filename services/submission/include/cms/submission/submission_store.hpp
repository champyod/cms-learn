#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>
#include <cms/submission/scoring.hpp>

namespace cms::submission {

inline constexpr std::string_view SUBMISSION_CALLER_SERVICE = "submission";
inline constexpr std::string_view SUBMISSION_SOURCE_BUCKET = "submissions";
inline constexpr std::string_view JUDGE_JOB_SUBJECT = "cms.judge.jobs.submission";
inline constexpr std::string_view SOURCE_DELETE_SUBJECT = "cms.domain.submission.source_delete";
inline constexpr std::string_view OBJECT_REF_PROTO_TYPE = "cms.v1.ObjectRef";
inline constexpr std::int64_t IDEMPOTENCY_TTL_HOURS = 168;
inline constexpr std::size_t MAX_CHECKER_MESSAGE_BYTES = 4096;

/// @brief Immutable source object writer injected into the submission store.
///
/// The implementation must write @p bytes under @p bucket/@p key and verify the stored object hashes
/// to @p sha256_hex; any failure is returned and create_submission fails closed before enqueueing.
class SourceObjectStore {
 public:
  virtual ~SourceObjectStore() = default;

  /// @brief Writes source bytes under the exact bucket/key recorded in the submission row.
  [[nodiscard]] virtual auto write_source(std::string_view bucket, std::string_view key,
                                          std::string_view bytes, std::string_view sha256_hex)
      -> Result<void> = 0;
};

/// @brief Immutable object reader used for source bytes and task archive size resolution.
class SourceObjectReader {
 public:
  virtual ~SourceObjectReader() = default;

  /// @brief Reads object bytes, refusing bytes whose SHA-256 differs from @p sha256_hex or whose
  ///        length exceeds @p max_bytes.
  [[nodiscard]] virtual auto read_source(std::string_view bucket, std::string_view key,
                                         std::string_view sha256_hex, std::size_t max_bytes)
      -> Result<std::string> = 0;

  /// @brief Returns the object's byte length without buffering its body.
  /// @param bucket Object store bucket.
  /// @param key Object key.
  /// @param max_bytes Largest acceptable length; larger objects fail `invalid_argument`.
  /// @return Exact byte length or a store error.
  [[nodiscard]] virtual auto object_size(std::string_view bucket, std::string_view key,
                                         std::size_t max_bytes) -> Result<std::int64_t> = 0;
};

/// @brief Grading inputs persisted with a submission and reused verbatim on rejudge.
struct GradingInputs {
  cms::judge::wire::TaskKind task_kind{cms::judge::wire::TaskKind::batch};
  cms::judge::wire::CheckerKind checker_kind{cms::judge::wire::CheckerKind::testlib};
  cms::judge::wire::ObjectRef task_archive_ref;
  std::int32_t time_limit_ms{DEFAULT_TIME_LIMIT_MS};
  std::int32_t memory_used_limit_mb{DEFAULT_MEMORY_USED_LIMIT_MB};
  std::int32_t memory_reserved_limit_mb{DEFAULT_MEMORY_RESERVED_LIMIT_MB};
  std::int32_t compile_time_limit_ms{DEFAULT_COMPILE_TIME_LIMIT_MS};
  std::int32_t compile_memory_limit_mb{DEFAULT_COMPILE_MEMORY_LIMIT_MB};
  std::int64_t output_limit_bytes{DEFAULT_OUTPUT_LIMIT_BYTES};
  std::int64_t max_binary_bytes{DEFAULT_MAX_BINARY_BYTES};
};

/// @brief Request to create one submission and its first immutable run.
struct CreateSubmissionInput {
  std::string idempotency_key;
  std::string principal_id;
  cms::judge::wire::TaskVersionRef task_ref;
  std::string classroom_id;
  std::string assignment_id;
  cms::judge::wire::LanguageId language{cms::judge::wire::LanguageId::unspecified};
  std::string source_bytes;
  bool in_olympiad_window{false};
  GradingInputs grading;
  std::string request_id;
  std::string traceparent;
};

/// @brief Created submission identifiers and the queued run status.
struct CreateSubmissionResult {
  std::string submission_id;
  std::string run_id;
  std::string job_id;
  std::string outbox_event_id;
  SubmissionStatus status{SubmissionStatus::queued};
  bool in_olympiad_window{false};
  std::string submitted_at;
};

/// @brief Stored submission row projection.
struct SubmissionRecord {
  std::string id;
  std::string principal_id;
  std::string task_id;
  std::int32_t task_version{0};
  std::string classroom_id;
  std::string assignment_id;
  std::string language;
  std::string source_bucket;
  std::string source_key;
  std::string source_sha256;
  std::int64_t source_size_bytes{0};
  bool in_olympiad_window{false};
  std::optional<std::string> active_run_id;
  std::string submitted_at;
  GradingInputs grading;
};

/// @brief Stored immutable run row projection.
struct SubmissionRunRecord {
  std::string id;
  std::string submission_id;
  std::int32_t run_number{0};
  std::string target_task_id;
  std::int32_t target_task_version{0};
  std::string reason;
  std::string status;
  std::optional<std::string> verdict;
  double total_score{0.0};
  double max_score{0.0};
  std::int32_t max_time_ms{0};
  std::int32_t max_memory_kb{0};
  std::string compiler_output;
  std::string sandbox_profile_version;
  std::string created_at;
  std::optional<std::string> finished_at;
};

/// @brief Submission with its complete run history.
struct SubmissionDetail {
  SubmissionRecord submission;
  std::vector<SubmissionRunRecord> runs;
};

/// @brief Filter and keyset pagination for listing submissions.
struct ListSubmissionsFilter {
  std::string principal_id;
  std::string task_id;
  std::string classroom_id;
  std::string assignment_id;
  std::int32_t page_size{DEFAULT_PAGE_SIZE};
  std::string page_token;
};

/// @brief One page of submission details.
struct ListSubmissionsResult {
  std::vector<SubmissionDetail> submissions;
  bool has_more{false};
  std::string next_page_token;
};

/// @brief Request to append a new immutable rejudge run using persisted grading inputs.
struct TriggerRejudgeInput {
  std::string idempotency_key;
  std::string submission_id;
  cms::judge::wire::TaskVersionRef target_task_ref;
  std::string reason;
  std::string request_id;
  std::string traceparent;
};

/// @brief Result of appending a rejudge run.
struct TriggerRejudgeResult {
  std::string run_id;
  std::int32_t run_number{0};
  std::string job_id;
  std::string outbox_event_id;
};

/// @brief Request to create or replace a scoped scoring policy.
struct SetScoringPolicyInput {
  std::string idempotency_key;
  std::string scope_kind;
  std::string scope_id;
  cms::judge::wire::ScoringMode mode{cms::judge::wire::ScoringMode::unspecified};
  bool fail_fast_subtask{true};
  bool expose_full_test_diagnostics{false};
  std::string subtask_weights_json;
  std::string request_id;
  std::string traceparent;
};

/// @brief PostgreSQL-backed submission store over `cms_submission` with actor authorization.
class SubmissionStore {
 public:
  /// @brief Binds the store to a connection pool and a source object writer.
  SubmissionStore(db::PgPool& pool, SourceObjectStore& object_store) noexcept;

  /// @brief Creates a submission, writes its immutable source object, and enqueues the JudgeJob.
  [[nodiscard]] auto create_submission(const cms::authz::ActorContext& actor,
                                       const CreateSubmissionInput& input)
      -> Result<CreateSubmissionResult>;

  /// @brief Loads one submission with its full run history (learners: own only).
  [[nodiscard]] auto get_submission(const cms::authz::ActorContext& actor,
                                    std::string_view submission_id) -> Result<SubmissionDetail>;

  /// @brief Lists submissions newest first with keyset pagination (learners: own only).
  [[nodiscard]] auto list_submissions(const cms::authz::ActorContext& actor,
                                      const ListSubmissionsFilter& filter)
      -> Result<ListSubmissionsResult>;

  /// @brief Appends a new immutable run from the persisted grading inputs and switches active_run_id.
  [[nodiscard]] auto trigger_rejudge(const cms::authz::ActorContext& actor,
                                     const TriggerRejudgeInput& input)
      -> Result<TriggerRejudgeResult>;

  /// @brief Upserts a scoring policy (admin/service with submission:grade only).
  [[nodiscard]] auto set_scoring_policy(const cms::authz::ActorContext& actor,
                                        const SetScoringPolicyInput& input) -> Result<std::string>;

  /// @brief Resolves the effective policy with precedence assignment > classroom > task > default.
  [[nodiscard]] auto resolve_scoring_policy(const cms::authz::ActorContext& actor,
                                            const std::string& task_id,
                                            const std::string& classroom_id,
                                            const std::string& assignment_id)
      -> Result<ScoringPolicy>;

  /// @brief Applies one judge event, enforcing scoring policy, diagnostics masking, and superseded runs.
  [[nodiscard]] auto apply_judge_event(const cms::authz::ActorContext& actor,
                                       const cms::judge::wire::JudgeEvent& event,
                                       std::string_view request_id,
                                       std::string_view traceparent) -> Result<bool>;

  /// @brief Erases a closed account's submissions and enqueues source object deletions.
  [[nodiscard]] auto erase_principal(const cms::authz::ActorContext& actor,
                                     std::string_view principal_id,
                                     std::string_view request_id = {},
                                     std::string_view traceparent = {}) -> Result<std::int64_t>;

  /// @brief Loads run diagnostics with policy-driven message masking on read.
  [[nodiscard]] auto load_run_diagnostics(const cms::authz::ActorContext& actor,
                                          std::string_view run_id)
      -> Result<std::vector<SubtaskScore>>;

  /// @brief Returns the principal UUID text owning @p submission_id for internal stream fan-out.
  [[nodiscard]] auto submission_owner(std::string_view submission_id) -> Result<std::string>;

  /// @brief Returns the effective `expose_full_test_diagnostics` toggle for @p submission_id.
  [[nodiscard]] auto diagnostics_exposed(std::string_view submission_id) -> Result<bool>;

 private:
  db::PgPool* pool_;
  SourceObjectStore* object_store_;
};

}  // namespace cms::submission
