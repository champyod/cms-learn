#include <cms/judge/run.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include <unistd.h>

namespace cms::judge {
namespace {

constexpr std::string_view COMPILE_INPUT = "compile.in";
constexpr std::string_view COMPILE_OUTPUT = "compile.out";
constexpr std::string_view COMPILE_ERROR = "compile.err";
constexpr std::string_view COMPILE_META = "compile.meta";
constexpr std::string_view PROGRAM = "./solution";
constexpr std::string_view SOURCE = "main.cpp";

auto read_text(const std::filesystem::path& path) -> std::string {
  auto stream = std::ifstream{path, std::ios::binary};
  auto buffer = std::ostringstream{};
  buffer << stream.rdbuf();
  return buffer.str();
}

auto write_text(const std::filesystem::path& path, std::string_view text) -> bool {
  auto stream = std::ofstream{path, std::ios::trunc | std::ios::binary};
  stream << text;
  return static_cast<bool>(stream);
}

constexpr std::int64_t KILOBYTES_PER_MEGABYTE = 1024;

/// Kilobytes rounded up to whole megabytes, so a message never claims less than was measured.
auto megabytes(std::int64_t kilobytes) -> std::int64_t {
  return (kilobytes + KILOBYTES_PER_MEGABYTE - 1) / KILOBYTES_PER_MEGABYTE;
}

auto trimmed(std::string_view text) -> std::string_view {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

/// The first non-blank line, for a detail sentence that names the compiler's reason without a whole log.
auto first_line(std::string_view text) -> std::string {
  auto cursor = std::size_t{0};
  while (cursor < text.size()) {
    const auto end = text.find('\n', cursor);
    const auto line = text.substr(cursor, end == std::string_view::npos ? text.size() - cursor
                                                                       : end - cursor);
    const auto first = line.find_first_not_of(" \t\r");
    if (first != std::string_view::npos) {
      return std::string{line.substr(first, line.find_last_not_of(" \t\r") - first + 1)};
    }
    if (end == std::string_view::npos) {
      break;
    }
    cursor = end + 1;
  }
  return {};
}

/// The sandbox has no PATH to search with, so a compiler named by name is resolved here, where the
/// runner's own environment answers.
auto resolve_program(std::string_view name) -> std::string {
  if (name.find('/') != std::string_view::npos) {
    return std::string{name};
  }
  const auto* path = std::getenv("PATH");
  if (path == nullptr) {
    return std::string{name};
  }
  const auto directories = std::string_view{path};
  auto start = std::size_t{0};
  while (start <= directories.size()) {
    const auto end = directories.find(':', start);
    const auto directory = directories.substr(start, end == std::string_view::npos ? std::string_view::npos
                                                                                 : end - start);
    const auto candidate = std::filesystem::path{directory} / std::string{name};
    if (::access(candidate.c_str(), X_OK) == 0) {
      return candidate.string();
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return std::string{name};
}

auto compile_run(const RunSettings& settings, const TaskRun& task,
                 const std::filesystem::path& box) -> RunSpec {
  auto spec = RunSpec{};
  spec.box_id = settings.box_id;
  spec.box_dir = box;
  spec.program = resolve_program(settings.compiler);
  spec.arguments = compile_arguments(task);
  spec.time_limit_ms = settings.compile_time_limit_ms;
  spec.wall_limit_ms = settings.compile_time_limit_ms + 10'000;
  spec.memory_reserved_limit_kb = settings.compile_memory_kb;
  spec.process_limit = 64;
  spec.input = std::string{COMPILE_INPUT};
  spec.output = std::string{COMPILE_OUTPUT};
  spec.error = std::string{COMPILE_ERROR};
  spec.meta = std::string{COMPILE_META};
  return spec;
}

auto case_run(const RunSettings& settings, const TaskRun& task, const std::filesystem::path& box)
    -> RunSpec {
  auto spec = RunSpec{};
  spec.box_id = settings.box_id;
  spec.box_dir = box;
  spec.program = std::string{PROGRAM};
  spec.time_limit_ms = task.time_limit_ms;
  spec.wall_limit_ms = task.time_limit_ms * 2 + 5'000;
  spec.memory_reserved_limit_kb = task.memory_reserved_limit_kb;
  return spec;
}

constexpr std::size_t VERDICT_DATA_BYTES = 400;

/// A UTF-8-safe cut, so a Thai case's data does not become a broken glyph at the boundary.
auto clipped(std::string_view text) -> std::string {
  if (text.size() <= VERDICT_DATA_BYTES) {
    return std::string{text};
  }
  auto end = VERDICT_DATA_BYTES;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
    --end;
  }
  return std::string{text.substr(0, end)};
}

auto is_clipped(std::string_view text) -> bool { return text.size() > VERDICT_DATA_BYTES; }

auto unsigned_number(std::string_view text) -> std::optional<std::int64_t> {
  if (text.empty()) {
    return std::nullopt;
  }
  auto value = std::int64_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

/// isolate reports the run's time as seconds with a decimal point; a detail shows whole milliseconds.
auto runtime_milliseconds(std::string_view seconds) -> std::optional<std::int64_t> {
  const auto dot = seconds.find('.');
  const auto whole = unsigned_number(seconds.substr(0, dot));
  if (!whole) {
    return std::nullopt;
  }
  auto fraction = std::int64_t{0};
  if (dot != std::string_view::npos) {
    auto digits = std::string{seconds.substr(dot + 1)};
    digits.resize(3, '0');
    const auto parsed = unsigned_number(digits);
    if (!parsed) {
      return std::nullopt;
    }
    fraction = *parsed;
  }
  return *whole * 1000 + fraction;
}

auto runtime_label(const RunOutcome& outcome) -> std::string {
  const auto entry = outcome.meta.find("time");
  if (entry == outcome.meta.end()) {
    return {};
  }
  const auto millis = runtime_milliseconds(trimmed(entry->second));
  if (!millis) {
    return {};
  }
  return std::to_string(*millis) + " ms";
}

}  // namespace

auto is_cpp_standard(std::string_view candidate) -> bool {
  return std::ranges::any_of(k_cpp_standards,
                             [candidate](std::string_view accepted) { return accepted == candidate; });
}

auto compile_arguments(const TaskRun& task) -> std::vector<std::string> {
  return {"-std=" + task.cpp_standard, "-O2", "-pipe", "-o", std::string{PROGRAM},
          std::string{SOURCE}};
}

auto resolve_cpp_standard(std::string_view site, std::string_view task) -> Result<std::string> {
  const auto chosen = task.empty() ? site : task;
  if (chosen.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "no C++ standard is named: the task declares none and judge.cpp_standard is unset"));
  }
  if (!is_cpp_standard(chosen)) {
    auto accepted = std::string{};
    for (const auto candidate : k_cpp_standards) {
      accepted += accepted.empty() ? std::string{candidate} : ", " + std::string{candidate};
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the C++ standard '" + std::string{chosen} +
                                           "' is not one the judge accepts: " + accepted));
  }
  return std::string{chosen};
}

auto database_verdict(SubmissionVerdict verdict) -> std::string_view {
  switch (verdict) {
    case SubmissionVerdict::accepted:
      return "ok";
    case SubmissionVerdict::wrong_answer:
      return "wrong_answer";
    case SubmissionVerdict::wrong_format:
      return "wrong_format";
    case SubmissionVerdict::partially_correct:
      return "partially_correct";
    case SubmissionVerdict::compile_error:
    case SubmissionVerdict::runtime_error:
    case SubmissionVerdict::time_limit_exceeded:
    case SubmissionVerdict::memory_limit_exceeded:
    case SubmissionVerdict::failed:
      return "failed";
    case SubmissionVerdict::checker_failed:
      return "check_failed";
  }
  return "failed";
}

auto submission_verdict_name(SubmissionVerdict verdict) -> std::string_view {
  switch (verdict) {
    case SubmissionVerdict::accepted:
      return "accepted";
    case SubmissionVerdict::wrong_answer:
      return "wrong_answer";
    case SubmissionVerdict::wrong_format:
      return "wrong_format";
    case SubmissionVerdict::partially_correct:
      return "partially_correct";
    case SubmissionVerdict::compile_error:
      return "compile_error";
    case SubmissionVerdict::runtime_error:
      return "runtime_error";
    case SubmissionVerdict::time_limit_exceeded:
      return "time_limit_exceeded";
    case SubmissionVerdict::memory_limit_exceeded:
      return "memory_limit_exceeded";
    case SubmissionVerdict::checker_failed:
      return "checker_failed";
    case SubmissionVerdict::failed:
      return "failed";
  }
  return "failed";
}

auto is_verdict_detail(std::string_view candidate) -> bool {
  return std::ranges::any_of(k_verdict_detail_levels,
                             [candidate](std::string_view accepted) { return accepted == candidate; });
}

auto resolve_verdict_detail(std::string_view site, std::string_view task) -> Result<VerdictDetail> {
  const auto chosen = task.empty() ? site : task;
  if (chosen.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "no verdict detail is named: the task declares none and judge.verdict_detail is unset"));
  }
  if (!is_verdict_detail(chosen)) {
    auto accepted = std::string{};
    for (const auto candidate : k_verdict_detail_levels) {
      accepted += accepted.empty() ? std::string{candidate} : ", " + std::string{candidate};
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the verdict detail '" + std::string{chosen} +
                                           "' is not a level the judge accepts: " + accepted));
  }
  if (chosen == "1") {
    return VerdictDetail::verdict_only;
  }
  if (chosen == "2") {
    return VerdictDetail::failing_case;
  }
  if (chosen == "3") {
    return VerdictDetail::failing_case_runtime;
  }
  return VerdictDetail::failing_case_data;
}

auto verdict_detail_name(VerdictDetail level) -> std::string_view {
  switch (level) {
    case VerdictDetail::verdict_only:
      return "1";
    case VerdictDetail::failing_case:
      return "2";
    case VerdictDetail::failing_case_runtime:
      return "3";
    case VerdictDetail::failing_case_data:
      return "4";
  }
  return "3";
}

auto failing_case_detail(VerdictDetail level, SubmissionVerdict verdict, const FailingCase& failure)
    -> std::string {
  auto detail = std::string{submission_verdict_name(verdict)};
  if (level == VerdictDetail::verdict_only) {
    return detail;
  }
  detail += ": case " + std::to_string(failure.number);
  if (level != VerdictDetail::failing_case && !failure.runtime.empty()) {
    detail += " (" + failure.runtime + ")";
  }
  if (!failure.reason.empty()) {
    detail += " — " + failure.reason;
  }
  if (level == VerdictDetail::failing_case_data) {
    detail += "\ninput: " + clipped(failure.input);
    detail += "\nexpected: " + clipped(failure.expected);
    detail += "\nactual: " + clipped(failure.actual);
    if (is_clipped(failure.input) || is_clipped(failure.expected) || is_clipped(failure.actual)) {
      detail += "\n(the case data was cut to " + std::to_string(VERDICT_DATA_BYTES) +
                " bytes per field)";
    }
  }
  return detail;
}

auto verdict_detail_with_reason(VerdictDetail level, SubmissionVerdict verdict,
                                std::string_view reason) -> std::string {
  auto detail = std::string{submission_verdict_name(verdict)};
  if (level == VerdictDetail::verdict_only || reason.empty()) {
    return detail;
  }
  detail += ": ";
  detail += reason;
  return detail;
}

/// Whether the run finished the way isolate reports a clean exit: `status: OK` from the supervisor's own
/// tests, or — as the real sandbox does — no status line at all, because it omits one when the program
/// exits zero, and an `exitcode: 0` instead.
auto sandbox_succeeded(const RunOutcome& outcome) -> bool {
  if (outcome.is_killed) {
    return false;
  }
  if (outcome.status == "OK") {
    return true;
  }
  if (!outcome.status.empty()) {
    return false;
  }
  const auto exitcode = outcome.meta.find("exitcode");
  return exitcode != outcome.meta.end() && exitcode->second == "0";
}

auto sandbox_verdict(const RunOutcome& outcome) -> Result<std::optional<SubmissionVerdict>> {
  if (sandbox_succeeded(outcome)) {
    return std::optional<SubmissionVerdict>{};
  }
  if (outcome.status.empty()) {
    const auto exitcode = outcome.meta.find("exitcode");
    if (exitcode != outcome.meta.end()) {
      return SubmissionVerdict::runtime_error;
    }
    if (outcome.meta.contains("killed")) {
      return SubmissionVerdict::time_limit_exceeded;
    }
  }
  if (outcome.status == "TO") {
    return SubmissionVerdict::time_limit_exceeded;
  }
  if (outcome.status == "ML") {
    return SubmissionVerdict::memory_limit_exceeded;
  }
  if (outcome.status == "SG" || outcome.status == "RE") {
    return SubmissionVerdict::runtime_error;
  }
  if (outcome.status == "XX") {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "the sandbox reported an internal error; the submission stays claimable"));
  }
  if (outcome.is_killed) {
    return SubmissionVerdict::time_limit_exceeded;
  }
  return std::unexpected(Error::make(
      ErrorCode::unavailable, "the sandbox reported no status; the run did not happen"));
}

/// The verdict a run's two memory limits earn, and the sentence naming the one it exceeded.
auto memory_verdict(const RunOutcome& outcome, std::int64_t used_limit_kb, std::int64_t reserved_limit_kb)
    -> Result<std::optional<Judgement>> {
  if (outcome.status == "ML") {
    return Judgement{
        .verdict = SubmissionVerdict::memory_limit_exceeded,
        .detail = "reserved memory: the program mapped more than the " +
                  std::to_string(megabytes(reserved_limit_kb)) + " MB reserved limit"};
  }
  if (outcome.status != "OK" || outcome.is_killed) {
    return std::nullopt;
  }
  const auto entry = outcome.meta.find("max-rss");
  if (entry == outcome.meta.end()) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "the sandbox reported no peak resident memory, so the used limit cannot be enforced; the submission stays "
        "claimable"));
  }
  const auto text = trimmed(entry->second);
  auto kilobytes = std::int64_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), kilobytes);
  if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "the sandbox reported a peak resident memory this judge cannot read (\"" + std::string{text} +
            "\"); the submission stays claimable"));
  }
  if (kilobytes > used_limit_kb) {
    return Judgement{.verdict = SubmissionVerdict::memory_limit_exceeded,
                     .detail = "used memory: the program touched " + std::to_string(megabytes(kilobytes)) +
                               " MB, above the " + std::to_string(megabytes(used_limit_kb)) + " MB used limit"};
  }
  return std::nullopt;
}

auto compile_verdict(const RunOutcome& outcome) -> std::optional<SubmissionVerdict> {
  if (sandbox_succeeded(outcome)) {
    return std::nullopt;
  }
  return SubmissionVerdict::compile_error;
}

auto checker_verdict(Verdict verdict) -> SubmissionVerdict {
  switch (verdict) {
    case Verdict::ok:
      return SubmissionVerdict::accepted;
    case Verdict::wrong_answer:
      return SubmissionVerdict::wrong_answer;
    case Verdict::wrong_format:
      return SubmissionVerdict::wrong_format;
    case Verdict::partially_correct:
      return SubmissionVerdict::partially_correct;
    case Verdict::failed:
      return SubmissionVerdict::failed;
    case Verdict::check_failed:
      return SubmissionVerdict::checker_failed;
  }
  return SubmissionVerdict::checker_failed;
}

auto judge_in_box(const RunSettings& settings, const TaskRun& task, std::string_view source,
                  const std::filesystem::path& box) -> Result<Judgement> {
  // The program's own files sit in the box directory the supervisor maps to /box; the streams isolate
  // redirects live inside the box root isolate creates, which is where it opens them by name.
  const auto sandbox_root = box / "box";
  if (!write_text(sandbox_root / std::string{SOURCE}, source) ||
      !write_text(sandbox_root / std::string{COMPILE_INPUT}, "")) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot stage the submission in the box"));
  }

  const auto compiled = run_sandboxed(compile_run(settings, task, box), settings.isolate);
  if (!compiled) {
    return std::unexpected(compiled.error());
  }
  if (const auto verdict = compile_verdict(*compiled)) {
    return Judgement{.verdict = *verdict,
                     .detail = verdict_detail_with_reason(
                         task.verdict_detail, *verdict,
                         first_line(read_text(sandbox_root / std::string{COMPILE_ERROR})))};
  }
  if (!std::filesystem::exists(sandbox_root / std::string{PROGRAM})) {
    return Judgement{
        .verdict = SubmissionVerdict::compile_error,
        .detail = verdict_detail_with_reason(task.verdict_detail, SubmissionVerdict::compile_error,
                                             "the compiler reported success but wrote no solution")};
  }

  const auto input_path = sandbox_root / "input.txt";
  const auto answer_path = sandbox_root / "answer.txt";
  const auto output_path = sandbox_root / "output.txt";
  std::error_code discarded;
  auto case_number = std::size_t{0};
  for (const auto& one : task.cases) {
    ++case_number;
    if (!write_text(input_path, one.input) || !write_text(answer_path, one.expected_output)) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "cannot stage a case in the box"));
    }
    std::filesystem::remove(output_path, discarded);

    const auto ran = run_sandboxed(case_run(settings, task, box), settings.isolate);
    if (!ran) {
      return std::unexpected(ran.error());
    }
    const auto sandbox = sandbox_verdict(*ran);
    if (!sandbox) {
      return std::unexpected(sandbox.error());
    }
    const auto memory =
        memory_verdict(*ran, task.memory_used_limit_kb, task.memory_reserved_limit_kb);
    if (!memory) {
      return std::unexpected(memory.error());
    }
    const auto actual = read_text(output_path);
    const auto failure = FailingCase{.number = case_number,
                                     .runtime = runtime_label(*ran),
                                     .reason = {},
                                     .input = one.input,
                                     .expected = one.expected_output,
                                     .actual = actual};
    if (*memory) {
      auto failed = failure;
      failed.reason = (*memory)->detail;
      return Judgement{.verdict = (*memory)->verdict,
                       .detail = failing_case_detail(task.verdict_detail, (*memory)->verdict, failed)};
    }
    if (*sandbox) {
      return Judgement{.verdict = **sandbox,
                       .detail = failing_case_detail(task.verdict_detail, **sandbox, failure)};
    }

    const auto checked = run_checker(task.checker, input_path.string(),
                                     output_path.string(), answer_path.string());
    if (!checked) {
      auto failed = failure;
      failed.reason = "the checker produced no verdict: " + checked.error().message;
      return Judgement{.verdict = SubmissionVerdict::checker_failed,
                       .detail = failing_case_detail(task.verdict_detail,
                                                     SubmissionVerdict::checker_failed, failed)};
    }
    if (*checked != Verdict::ok) {
      const auto verdict = checker_verdict(*checked);
      return Judgement{.verdict = verdict,
                       .detail = failing_case_detail(task.verdict_detail, verdict, failure)};
    }
  }
  return Judgement{.verdict = SubmissionVerdict::accepted,
                   .detail = task.verdict_detail == VerdictDetail::verdict_only
                                 ? std::string{submission_verdict_name(SubmissionVerdict::accepted)}
                                 : std::string{"every case matched the answer"}};
}

auto judge_submission(const RunSettings& settings, const TaskRun& task, std::string_view source)
    -> Result<Judgement> {
  if (task.cases.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "the task has no cases; nothing would be proven"));
  }
  const auto box = prepare_box(settings.box_id, settings.isolate);
  if (!box) {
    return std::unexpected(box.error());
  }
  const auto judgement = judge_in_box(settings, task, source, *box);
  const auto cleaned = discard_box(settings.box_id, settings.isolate);
  if (!judgement) {
    return std::unexpected(judgement.error());
  }
  // A box that could not be cleaned up holds a UID range until someone notices; report it, never swallow it.
  if (!cleaned) {
    return std::unexpected(cleaned.error());
  }
  return judgement;
}

}  // namespace cms::judge
