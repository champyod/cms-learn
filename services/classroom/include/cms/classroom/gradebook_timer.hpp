#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::classroom {

inline constexpr std::int64_t MICROS_PER_DAY = 86'400 * MICROS_PER_SECOND;
inline constexpr double MAX_RAW_SCORE = 1'000'000.0;
inline constexpr std::size_t MAX_GRADEBOOK_EXPORT_BYTES = 16U * 1024U * 1024U;
inline constexpr std::int32_t GRADEBOOK_EXPORT_PAGE_SIZE = 200;

struct StartOlympiadTimer {
  std::string idempotency_key;
  std::string assignment_id;
  std::string principal_id;
};

/// @brief A personal Olympiad timer as the server clock sees it.
struct OlympiadTimer {
  std::string timer_session_id;
  std::int64_t started_at_us{0};
  std::int64_t ends_at_us{0};
  bool is_active{false};
  std::int64_t remaining_seconds{0};
};

/// @brief Starts the simulated personal Olympiad timer using the database server's UTC clock.
/// @param tx Active transaction (caller commits).
/// @param actor The learner themself or a classroom manager.
/// @param request Assignment and principal; an idempotent replay returns the original session.
/// @return Session with `ends_at = started_at + olympiad_window_seconds + extra_time_seconds`. Fails with
///         `conflict` before `open_at`, after the effective due date, or on a second start without a replayed key.
[[nodiscard]] auto start_olympiad_timer(db::PgTransaction& tx, const authz::ActorContext& actor,
                                        const StartOlympiadTimer& request) -> Result<OlympiadTimer>;

/// @brief Reads a personal Olympiad timer with server-UTC remaining time.
/// @param tx Active transaction.
/// @param actor The learner themself or a classroom manager.
/// @param assignment_id Assignment UUID text.
/// @param principal_id Learner UUID text.
/// @return Timer, or `not_found` when none was started.
[[nodiscard]] auto get_olympiad_timer(db::PgTransaction& tx, const authz::ActorContext& actor,
                                      std::string_view assignment_id, std::string_view principal_id)
    -> Result<OlympiadTimer>;

/// @brief Time and policy facts that decide how a graded submission counts.
struct SubmissionPolicy {
  std::optional<std::int64_t> open_at_us;
  std::optional<std::int64_t> due_at_us;
  std::optional<std::int64_t> extended_due_at_us;
  std::optional<std::int64_t> timer_ends_at_us;
  bool has_olympiad_window{false};
  LatePolicy late_policy{LatePolicy::allow_full};
  double penalty_percent_per_day{0.0};
};

enum class SubmissionPhase : std::uint8_t { in_window, upsolve };

struct SubmissionDecision {
  SubmissionPhase phase{SubmissionPhase::in_window};
  bool is_late{false};
  std::int64_t days_late{0};
  double penalty_percent{0.0};
  double adjusted_score{0.0};
};

/// @brief Running totals for one learner and assignment.
struct GradeLedger {
  double in_window_score{0.0};
  double upsolve_score{0.0};
  double final_score{0.0};
  bool is_late{false};
};

/// @brief The deadline a submission is measured against.
/// @param policy Policy facts.
/// @return Personal timer end when a timer exists, else the later of `due_at` and `extended_due_at`, else none.
[[nodiscard]] auto effective_deadline_us(const SubmissionPolicy& policy) -> std::optional<std::int64_t>;

/// @brief Decides whether a submission is in-window or upsolving and applies the late policy.
/// @param policy Policy facts.
/// @param submitted_at_us Server-UTC submission instant in epoch microseconds.
/// @param raw_score Finite score in `[0, MAX_RAW_SCORE]`.
/// @return Decision, or `invalid_argument` for a non-finite score and `conflict` when the assignment is not
///         open, an Olympiad timer was never started, or the late policy is `disallow` past the deadline.
[[nodiscard]] auto evaluate_submission(const SubmissionPolicy& policy, std::int64_t submitted_at_us,
                                       double raw_score) -> Result<SubmissionDecision>;

/// @brief Folds a decision into the learner's totals.
/// @param previous Totals before the submission.
/// @param decision Outcome of `evaluate_submission`.
/// @param has_olympiad_window True for Olympiad assignments, whose official score is the in-window score.
/// @return Updated totals; every score is the monotone maximum of what was seen.
[[nodiscard]] auto merge_gradebook_scores(const GradeLedger& previous, const SubmissionDecision& decision,
                                          bool has_olympiad_window) -> GradeLedger;

struct GradedSubmission {
  std::string assignment_id;
  std::string principal_id;
  double raw_score{0.0};
  std::optional<std::int64_t> submitted_at_us;
};

struct GradebookEntry {
  std::string assignment_id;
  std::string principal_id;
  double in_window_score{0.0};
  double upsolve_score{0.0};
  double final_score{0.0};
  bool is_late{false};
};

struct GradedSubmissionOutcome {
  GradebookEntry entry;
  SubmissionDecision decision;
};

/// @brief Records one graded submission using the server-recorded submission instant.
/// @param tx Active transaction (caller commits).
/// @param actor Submission service holding `submission:grade`, or a classroom manager.
/// @param submission Assignment, learner, raw score and optional server-recorded submission instant;
///        a missing instant uses the database clock and a future one is `invalid_argument`.
/// @return Updated gradebook entry and the decision taken.
[[nodiscard]] auto record_graded_submission(db::PgTransaction& tx, const authz::ActorContext& actor,
                                            const GradedSubmission& submission)
    -> Result<GradedSubmissionOutcome>;

struct GradebookCell {
  std::string assignment_id;
  double in_window_score{0.0};
  double upsolve_score{0.0};
  double final_score{0.0};
  bool is_late{false};
  double max_score{100.0};
};

struct GradebookRow {
  std::string principal_id;
  std::string display_name;
  std::vector<GradebookCell> cells;
};

struct GradebookPage {
  std::vector<AssignmentRecord> assignments;
  std::vector<GradebookRow> rows;
  PageInfo page_info;
};

/// @brief Reads one page of learners with one cell per assignment.
/// @param tx Active transaction.
/// @param actor Classroom manager.
/// @param classroom_id Classroom UUID text.
/// @param page Pagination request over learners.
/// @return Assignments, learner rows and cursor.
[[nodiscard]] auto get_gradebook(db::PgTransaction& tx, const authz::ActorContext& actor,
                                 std::string_view classroom_id, const PageRequest& page)
    -> Result<GradebookPage>;

struct GradebookCsv {
  std::string csv;
  std::string filename;
};

/// @brief Exports the whole gradebook as RFC 4180 CSV with formula-injection neutralisation on every cell.
/// @param tx Active transaction.
/// @param actor Classroom manager.
/// @param classroom_id Classroom UUID text.
/// @return CSV text and a filename derived from the classroom slug.
[[nodiscard]] auto export_gradebook_csv(db::PgTransaction& tx, const authz::ActorContext& actor,
                                        std::string_view classroom_id) -> Result<GradebookCsv>;

/// @brief Server-UTC eligibility verdict for one learner and assignment.
struct SubmissionEligibility {
  bool allowed{false};
  bool in_olympiad_window{false};
  LatePolicy late_policy{LatePolicy::allow_full};
  std::optional<std::int64_t> deadline_at_us{};
  std::int32_t extra_time_seconds{0};
  std::optional<std::int64_t> extended_due_at_us{};
  std::string denial_code{"ok"};
};

/// @brief Evaluates whether a learner may submit to an assignment at server-UTC now.
/// @param tx Active transaction.
/// @param actor Submission service, classroom manager, or the learner themself.
/// @param classroom_id Classroom UUID text the assignment must belong to.
/// @param assignment_id Assignment UUID text.
/// @param principal_id Learner principal UUID text.
/// @return Eligibility verdict naming `not_open`, `timer_not_started`, `late_disallowed`,
///         `assignment_mismatch`, `not_member`, or `ok` in `denial_code`.
[[nodiscard]] auto evaluate_submission_eligibility(db::PgTransaction& tx,
                                                   const authz::ActorContext& actor,
                                                   std::string_view classroom_id,
                                                   std::string_view assignment_id,
                                                   std::string_view principal_id)
    -> Result<SubmissionEligibility>;

}  // namespace cms::classroom
