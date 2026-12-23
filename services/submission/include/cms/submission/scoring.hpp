#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::submission {

inline constexpr std::size_t MAX_SOURCE_BYTES = 1024U * 1024U;
inline constexpr std::size_t MAX_IDEMPOTENCY_KEY_BYTES = 256;
inline constexpr std::size_t MAX_REASON_BYTES = 512;
inline constexpr std::size_t MAX_TASK_ID_BYTES = 128;
inline constexpr std::int32_t MAX_TASK_VERSION = 1'000'000;
inline constexpr std::int32_t MAX_SUBTASK_POSITION = 1024;
inline constexpr std::size_t MAX_SUBTASK_WEIGHT_ENTRIES = 1024;
inline constexpr std::int32_t DEFAULT_PAGE_SIZE = 50;
inline constexpr std::int32_t MAX_PAGE_SIZE = 200;
inline constexpr std::int32_t DEFAULT_TIME_LIMIT_MS = 2000;
inline constexpr std::int32_t DEFAULT_MEMORY_USED_LIMIT_MB = 256;
inline constexpr std::int32_t DEFAULT_MEMORY_RESERVED_LIMIT_MB = 512;
inline constexpr std::int32_t DEFAULT_COMPILE_TIME_LIMIT_MS = 10'000;
inline constexpr std::int32_t DEFAULT_COMPILE_MEMORY_LIMIT_MB = 1024;
inline constexpr std::int64_t DEFAULT_OUTPUT_LIMIT_BYTES = 64LL * 1024 * 1024;
inline constexpr std::int64_t DEFAULT_MAX_BINARY_BYTES = 32LL * 1024 * 1024;

enum class SubmissionStatus : std::uint8_t { queued, compiling, running, finished, system_failed };

/// @brief A subtask's point value and prerequisite subtasks.
struct SubtaskSpec {
  std::int32_t position{0};
  double max_points{0.0};
  std::vector<std::int32_t> depends_on_positions;
};

/// @brief One executed testcase result fed into scoring.
struct TestCaseResult {
  std::int32_t subtask_position{0};
  std::int32_t test_ordinal{0};
  cms::judge::wire::Verdict verdict{cms::judge::wire::Verdict::unspecified};
  std::int32_t time_ms{0};
  std::int32_t memory_kb{0};
  double score_fraction{0.0};
  std::string checker_message;
};

/// @brief Scored subtask with its retained testcase diagnostics.
struct SubtaskScore {
  std::int32_t subtask_position{0};
  double earned_points{0.0};
  double max_points{0.0};
  cms::judge::wire::Verdict aggregate_verdict{cms::judge::wire::Verdict::unspecified};
  bool short_circuited{false};
  std::vector<TestCaseResult> testcases;
};

/// @brief Per-run scoring verdict and per-subtask breakdown.
struct RunScore {
  std::vector<SubtaskScore> subtasks;
  double total_score{0.0};
  double max_score{0.0};
  cms::judge::wire::Verdict verdict{cms::judge::wire::Verdict::unspecified};
};

/// @brief Effective scoring policy for a submission scope (assignment > classroom > task > default).
struct ScoringPolicy {
  cms::judge::wire::ScoringMode mode{cms::judge::wire::ScoringMode::best_per_subtask};
  bool fail_fast_subtask{true};
  bool expose_full_test_diagnostics{false};
  std::map<std::int32_t, double> subtask_weights;
};

/// @brief Returns the database spelling of a submission status.
/// @param status Status enumerator.
/// @return Lowercase token.
[[nodiscard]] auto submission_status_token(SubmissionStatus status) noexcept -> std::string_view;

/// @brief Fail-closed parser for a submission status token.
/// @param text Database spelling.
/// @return Status or `invalid_argument`.
[[nodiscard]] auto parse_submission_status(std::string_view text) -> Result<SubmissionStatus>;

/// @brief Returns the database spelling of a scoring mode.
/// @param mode Scoring mode.
/// @return `best_per_subtask`, `best_single_submission` or `binary`.
[[nodiscard]] auto scoring_mode_token(cms::judge::wire::ScoringMode mode) noexcept -> std::string_view;

/// @brief Fail-closed parser for a scoring mode token.
/// @param text Database spelling.
/// @return Scoring mode or `invalid_argument`.
[[nodiscard]] auto parse_scoring_mode(std::string_view text)
    -> Result<cms::judge::wire::ScoringMode>;

/// @brief Validates a source upload against the 1 MiB cap.
/// @param source_size_bytes Uploaded size.
/// @return Success or `invalid_argument` naming the cap.
[[nodiscard]] auto validate_source_size(std::size_t source_size_bytes) -> Result<void>;

/// @brief Parses `subtask_weights_json` as a strict JSON object of decimal positions to positive finite weights.
/// @param json_text Stored jsonb text; empty or `{}` yields an empty map.
/// @return Weights or `invalid_argument` naming the malformed entry.
[[nodiscard]] auto parse_subtask_weights_json(std::string_view json_text)
    -> Result<std::map<std::int32_t, double>>;

/// @brief Serializes weights to a canonical JSON object with sorted keys.
/// @param weights Position to weight map.
/// @return JSON text, `{}` when empty.
[[nodiscard]] auto format_subtask_weights_json(const std::map<std::int32_t, double>& weights)
    -> std::string;

/// @brief Validates a policy against the task's subtask list.
/// @param policy Scoring policy.
/// @param subtasks Declared subtasks.
/// @return Success or `invalid_argument` naming the mismatch.
[[nodiscard]] auto validate_policy(const ScoringPolicy& policy, std::span<const SubtaskSpec> subtasks)
    -> Result<void>;

/// @brief Scores one run under a policy with fail-fast short-circuiting and prerequisite skipping.
///
/// `best_per_subtask` and `best_single_submission` sum weighted subtask points; `binary` awards the
/// full maximum only when every subtask is fully solved. A subtask whose prerequisite did not pass is
/// marked `short_circuited` and earns zero. `fail_fast_subtask` stops a subtask after its first
/// non-`ok` test and omits the remaining tests from the result.
/// @param policy Effective scoring policy.
/// @param subtasks Declared subtasks in position order.
/// @param results Executed testcase results.
/// @return Per-run score or `invalid_argument` for malformed inputs.
[[nodiscard]] auto score_run(const ScoringPolicy& policy, std::span<const SubtaskSpec> subtasks,
                             std::span<const TestCaseResult> results) -> Result<RunScore>;

/// @brief Applies the diagnostics exposure toggle to retained checker messages.
///
/// With `expose_full_test_diagnostics` off, only the first failing test of each subtask keeps its
/// checker message; every other test message is cleared.
/// @param policy Scoring policy.
/// @param score Run score mutated in place.
void apply_diagnostics_policy(const ScoringPolicy& policy, RunScore& score);

/// @brief Selects the best single submission's score under `best_single_submission`.
/// @param runs Scores of one principal's runs in creation order.
/// @return Index of the maximum total score (earliest on ties), or nothing for an empty list.
[[nodiscard]] auto select_best_single_submission(std::span<const RunScore> runs)
    -> std::optional<std::size_t>;

/// @brief Applies the policy's mode to a principal's run scores.
///
/// `best_per_subtask` and `best_single_submission` return the best single run's score when one exists;
/// `binary` zeros every non-full run and keeps full-score runs.
/// @param policy Scoring policy.
/// @param runs Scores of one principal's runs.
/// @return Resulting score, or nothing for an empty list.
[[nodiscard]] auto apply_mode_to_runs(const ScoringPolicy& policy, std::span<const RunScore> runs)
    -> std::optional<RunScore>;

}  // namespace cms::submission
