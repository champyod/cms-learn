#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {

/// @brief Outcome of the interactor process for one interactive testcase.
enum class InteractorOutcome : std::uint8_t { finished, contestant_lost, interactor_failed };

/// @brief Two-pipe wiring contract between contestant and interactor (ADR 0070).
struct InteractivePipes {
  bool student_stdin_from_interactor_stdout{true};
  bool interactor_stdin_from_student_stdout{true};
  bool interactor_log_is_checker_output{true};
  std::vector<std::string> argv_template;
};

/// @brief Pure execution plan for one Olympiad task kind.
struct ExecutionPlan {
  wire::TaskKind task_kind{wire::TaskKind::unspecified};
  wire::CheckerKind checker_kind{wire::CheckerKind::unspecified};
  bool needs_student_compile{true};
  bool links_grader{false};
  bool needs_student_run{true};
  bool needs_interactor{false};
  bool needs_checker{true};
  std::string stdin_source;
  std::string stdout_sink;
  std::vector<std::string> student_argv_template;
  std::vector<std::string> checker_argv_template;
  std::vector<std::string> interactor_argv_template;
};

/// @brief Builds the execution plan for a task and checker kind.
/// @param task_kind Olympiad task kind (Batch, Interactive, IOI Grader-linked, Output-only).
/// @param checker_kind Checker kind from the job.
/// @return Plan or `invalid_argument` for unsupported combinations or unspecified kinds.
[[nodiscard]] auto plan_task_execution(wire::TaskKind task_kind, wire::CheckerKind checker_kind)
    -> Result<ExecutionPlan>;

/// @brief Maps a testlib checker exit code to a verdict (nothing above testlib re-derives verdicts).
/// @param exit_code Process exit code; negative means signal termination.
/// @return Verdict: 0 ok, 1 wrong_answer, 2/4/8 wrong_format, 3 check_failed, 5/16..31 partially_correct, <0 system_failed, else check_failed.
[[nodiscard]] auto map_checker_exit_code(int exit_code) noexcept -> wire::Verdict;

/// @brief Maps an interactor exit code per ADR 0070.
/// @param exit_code Interactor exit code.
/// @return `finished` for 0, `contestant_lost` for 1, `interactor_failed` for anything else.
[[nodiscard]] auto map_interactor_exit_code(int exit_code) noexcept -> InteractorOutcome;

/// @brief Returns the fixed interactive two-pipe contract and interactor argv template.
/// @return Pipe wiring and `{interactor} {input} {answer}` template.
[[nodiscard]] auto interactive_pipe_contract() -> InteractivePipes;

}  // namespace cms::judge::nsjail
