#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/supervisor.hpp>
#include <cms/judge/verdict.hpp>

namespace cms::judge {

/// @brief Every standard a compile line may name, and the one list the resolution below accepts.
///
/// The task field's choices mirror this list; the judge refuses anything outside it by name, so a setting or
/// a field a reader typed by hand cannot reach the compiler as an argument. The values are the dialects
/// g++ 16 compiles under, in the two spellings the compile line accepts — the plain one and the gnu one
/// that permits GNU extensions (the dialect IOI's published compile line uses).
inline constexpr std::array<std::string_view, 4> k_cpp_standards{"gnu++17", "c++17", "gnu++20", "c++20"};

/// @brief Whether @p candidate is a standard the judge accepts.
[[nodiscard]] auto is_cpp_standard(std::string_view candidate) -> bool;

/// @brief The standard one submission compiles with: the task's value when it names one, else the site's.
///
/// @param site The site's setting, or the declared default when no row exists.
/// @param task The value of the task's optional cpp_standard field, empty when it declares none.
/// @return The chosen standard, or invalid_argument naming the value that is not accepted.
[[nodiscard]] auto resolve_cpp_standard(std::string_view site, std::string_view task) -> Result<std::string>;

/// @brief Every verdict a judged submission can reach, including the ones the database spells differently.
enum class SubmissionVerdict : std::uint8_t {
  accepted,
  wrong_answer,
  wrong_format,
  partially_correct,
  compile_error,
  runtime_error,
  time_limit_exceeded,
  memory_limit_exceeded,
  checker_failed,
  failed,
};

/// @brief How much of a failing case a verdict shows.
///
/// The levels are cumulative: each adds to the one before it, and only the last hands a learner the case's
/// input, expected output and actual output.
enum class VerdictDetail : std::uint8_t {
  verdict_only = 1,
  failing_case = 2,
  failing_case_runtime = 3,
  failing_case_data = 4,
};

/// @brief Every level a site setting or a task field may name, as the text those rows hold.
inline constexpr std::array<std::string_view, 4> k_verdict_detail_levels{"1", "2", "3", "4"};

/// @brief Whether @p candidate is a level the judge accepts.
[[nodiscard]] auto is_verdict_detail(std::string_view candidate) -> bool;

/// @brief The level one verdict is written at: the task's value when it names one, else the site's.
///
/// @param site The site's setting, or the declared default when no row exists.
/// @param task The value of the task's optional verdict_detail field, empty when it declares none.
/// @return The chosen level, or invalid_argument naming the value that is not accepted.
[[nodiscard]] auto resolve_verdict_detail(std::string_view site, std::string_view task)
    -> Result<VerdictDetail>;

/// @brief The text a row holds for @p level, which is also what an operator types.
[[nodiscard]] auto verdict_detail_name(VerdictDetail level) -> std::string_view;

/// @brief One failing case, as a detail may show it.
struct FailingCase {
  /// 1-based, in the order the task's examples run.
  std::size_t number{0};
  /// The run's time, already worded (`31 ms`); empty when the sandbox reported none.
  std::string runtime;
  /// Why the verdict was reached when it has a reason beyond its name; empty otherwise.
  std::string reason;
  std::string_view input;
  std::string_view expected;
  std::string_view actual;
};

/// @brief The detail text for a failing case at @p level.
///
/// Level 1 is the verdict's word and nothing else; level 2 names the case; level 3 adds its runtime; level 4
/// adds the case's input, expected output and actual output, each cut to a bounded size with a sentence
/// saying so. No level below 4 carries the case's data.
[[nodiscard]] auto failing_case_detail(VerdictDetail level, SubmissionVerdict verdict,
                                       const FailingCase& failure) -> std::string;

/// @brief The detail text for a verdict with no case — a compile error — at @p level.
[[nodiscard]] auto verdict_detail_with_reason(VerdictDetail level, SubmissionVerdict verdict,
                                              std::string_view reason) -> std::string;

/// @brief One judged submission: what was decided, and the sentence that explains it.
struct Judgement {
  SubmissionVerdict verdict{SubmissionVerdict::failed};
  std::string detail;
};

/// @brief How a judgement is spelled in `submissions.verdict`, which has no compile or runtime names.
[[nodiscard]] auto database_verdict(SubmissionVerdict verdict) -> std::string_view;

/// @brief How a verdict is spelled in the runner's output and in `submissions.verdict_detail`.
[[nodiscard]] auto submission_verdict_name(SubmissionVerdict verdict) -> std::string_view;

/// @brief The verdict a sandbox report means, or nothing when the program finished and the checker decides.
/// @return Nothing for a clean `OK`; a verdict for TO, ML, SG and RE; or an error when the sandbox itself
/// failed, which leaves the submission claimable rather than giving it a verdict.
[[nodiscard]] auto sandbox_verdict(const RunOutcome& outcome) -> Result<std::optional<SubmissionVerdict>>;

/// @brief The verdict a compile run means; nothing when the compiler reported success.
[[nodiscard]] auto compile_verdict(const RunOutcome& outcome) -> std::optional<SubmissionVerdict>;

/// @brief The verdict a run's two memory limits earn, and a sentence naming the one that was exceeded.
///
/// `ML` from the sandbox is the reserved limit: `isolate --mem` limits address space. A clean run is then
/// judged against its used limit from the peak resident size in the same report. Any other status decides
/// the run on its own and leaves memory to that verdict.
///
/// @return Nothing when neither limit was exceeded (or when another status owns the verdict); a judgement when
/// one was; or an error when a clean report carries no readable peak resident size, because a limit nobody
/// measured cannot be enforced — the submission stays claimable rather than passing unmeasured.
[[nodiscard]] auto memory_verdict(const RunOutcome& outcome, std::int64_t used_limit_kb,
                                  std::int64_t reserved_limit_kb)
    -> Result<std::optional<Judgement>>;

/// @brief The verdict a checker's answer becomes; only `ok` is an acceptance.
[[nodiscard]] auto checker_verdict(Verdict verdict) -> SubmissionVerdict;

/// @brief One case: what the program reads, and the answer the checker compares against.
struct Case {
  std::string input;
  std::string expected_output;
};

/// @brief One submission's task, as the judge needs it to run the submission.
struct TaskRun {
  std::int64_t time_limit_ms{1000};
  /// The memory the program may touch, checked against the peak resident size isolate reports.
  std::int64_t memory_used_limit_kb{262144};
  /// The address space the program may map, passed to isolate as `--mem`.
  std::int64_t memory_reserved_limit_kb{262144};
  std::string checker;
  /// What the compile line names; it is resolved before a run (resolve_cpp_standard) and never defaulted here.
  std::string cpp_standard;
  /// How much of a failing case the run may show; resolved before a run, never defaulted here.
  VerdictDetail verdict_detail{VerdictDetail::failing_case_runtime};
  std::vector<Case> cases;
};

/// @brief The arguments a compile passes to the compiler, in order, for @p task's standard.
///
/// The judge builds its compile spec from this and nothing else names the standard, so a case reads the
/// same list the sandbox receives rather than the value the caller resolved.
[[nodiscard]] auto compile_arguments(const TaskRun& task) -> std::vector<std::string>;

/// @brief Where and with what one submission is run.
struct RunSettings {
  std::string isolate;
  std::string compiler{"g++"};
  std::string box_id{"0"};
  std::int64_t compile_time_limit_ms{60000};
  std::int64_t compile_memory_kb{1048576};
};

/// @brief Compiles the source in a sandbox, runs every case, and checks each one.
///
/// @param settings The sandbox, compiler and box to use.
/// @param task The task's limits, checker and cases.
/// @param source The submission's C++ source, as the learner wrote it.
/// @return The judgement, or an error when the sandbox or compiler could not run at all. A compile
/// failure is a judgement, not an error, and a task with no cases is a refusal.
[[nodiscard]] Result<Judgement> judge_submission(const RunSettings& settings, const TaskRun& task,
                                                 std::string_view source);

}  // namespace cms::judge
