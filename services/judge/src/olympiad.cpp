#include <cms/judge/olympiad.hpp>

#include <string>
#include <vector>

namespace cms::judge::nsjail {
namespace {

auto checker_argv() -> std::vector<std::string> {
  return {"{checker}", "{input}", "{output}", "{answer}"};
}

auto interactor_argv() -> std::vector<std::string> {
  return {"{interactor}", "{input}", "{answer}"};
}

auto is_static_checker(wire::CheckerKind kind) noexcept -> bool {
  return kind == wire::CheckerKind::standard || kind == wire::CheckerKind::token ||
         kind == wire::CheckerKind::testlib;
}

}  // namespace

auto plan_task_execution(wire::TaskKind task_kind, wire::CheckerKind checker_kind)
    -> Result<ExecutionPlan> {
  if (task_kind == wire::TaskKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task kind is unspecified"));
  }
  if (checker_kind == wire::CheckerKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "checker kind is unspecified"));
  }
  auto plan = ExecutionPlan{};
  plan.task_kind = task_kind;
  plan.checker_kind = checker_kind;
  switch (task_kind) {
    case wire::TaskKind::batch:
      if (!is_static_checker(checker_kind)) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "batch tasks require a standard, token, or testlib checker"));
      }
      plan.needs_student_compile = true;
      plan.needs_student_run = true;
      plan.needs_checker = true;
      plan.stdin_source = "input_file";
      plan.stdout_sink = "capture";
      plan.student_argv_template = {"{binary}"};
      plan.checker_argv_template = checker_argv();
      return plan;
    case wire::TaskKind::interactive:
      if (checker_kind != wire::CheckerKind::interactive) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "interactive tasks require the interactive checker kind"));
      }
      plan.needs_student_compile = true;
      plan.links_grader = false;
      plan.needs_student_run = true;
      plan.needs_interactor = true;
      plan.needs_checker = true;
      plan.stdin_source = "interactor_pipe";
      plan.stdout_sink = "interactor_pipe";
      plan.student_argv_template = {"{binary}"};
      plan.checker_argv_template = checker_argv();
      plan.interactor_argv_template = interactor_argv();
      return plan;
    case wire::TaskKind::grader_linked:
      if (!is_static_checker(checker_kind)) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "grader-linked tasks require a standard, token, or testlib checker"));
      }
      plan.needs_student_compile = true;
      plan.links_grader = true;
      plan.needs_student_run = true;
      plan.needs_checker = true;
      plan.stdin_source = "input_file";
      plan.stdout_sink = "capture";
      plan.student_argv_template = {"{binary}"};
      plan.checker_argv_template = checker_argv();
      return plan;
    case wire::TaskKind::output_only:
      if (!is_static_checker(checker_kind)) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "output-only tasks require a standard, token, or testlib checker"));
      }
      plan.needs_student_compile = false;
      plan.needs_student_run = false;
      plan.needs_interactor = false;
      plan.needs_checker = true;
      plan.stdin_source = "none";
      plan.stdout_sink = "none";
      plan.checker_argv_template = checker_argv();
      return plan;
    case wire::TaskKind::unspecified:
      break;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "task kind is unspecified"));
}

auto map_checker_exit_code(int exit_code) noexcept -> wire::Verdict {
  if (exit_code < 0) {
    return wire::Verdict::system_failed;
  }
  switch (exit_code) {
    case 0:
      return wire::Verdict::ok;
    case 1:
      return wire::Verdict::wrong_answer;
    case 2:
    case 4:
    case 8:
      return wire::Verdict::wrong_format;
    case 3:
      return wire::Verdict::check_failed;
    case 5:
      return wire::Verdict::partially_correct;
    default:
      if (exit_code >= 16 && exit_code <= 31) {
        return wire::Verdict::partially_correct;
      }
      return wire::Verdict::check_failed;
  }
}

auto map_interactor_exit_code(int exit_code) noexcept -> InteractorOutcome {
  if (exit_code == 0) {
    return InteractorOutcome::finished;
  }
  if (exit_code == 1) {
    return InteractorOutcome::contestant_lost;
  }
  return InteractorOutcome::interactor_failed;
}

auto interactive_pipe_contract() -> InteractivePipes {
  return InteractivePipes{
      .student_stdin_from_interactor_stdout = true,
      .interactor_stdin_from_student_stdout = true,
      .interactor_log_is_checker_output = true,
      .argv_template = interactor_argv(),
  };
}

}  // namespace cms::judge::nsjail
