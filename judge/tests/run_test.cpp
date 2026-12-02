#include <cms/judge/run.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>

namespace {

using cms::judge::SubmissionVerdict;

auto outcome(std::string status, bool is_killed = false) -> cms::judge::RunOutcome {
  auto value = cms::judge::RunOutcome{};
  value.status = std::move(status);
  value.is_killed = is_killed;
  return value;
}

auto sandbox_of(const cms::judge::RunOutcome& value) -> std::optional<SubmissionVerdict> {
  const auto mapped = cms::judge::sandbox_verdict(value);
  REQUIRE(mapped.has_value());
  return *mapped;
}

}  // namespace

TEST_CASE("a clean run leaves the verdict to the checker") {
  CHECK(!sandbox_of(outcome("OK")).has_value());
}

TEST_CASE("a sandbox status maps to the run's verdict") {
  CHECK(sandbox_of(outcome("TO")) == SubmissionVerdict::time_limit_exceeded);
  CHECK(sandbox_of(outcome("ML")) == SubmissionVerdict::memory_limit_exceeded);
  CHECK(sandbox_of(outcome("SG")) == SubmissionVerdict::runtime_error);
  CHECK(sandbox_of(outcome("RE")) == SubmissionVerdict::runtime_error);
  CHECK(sandbox_of(outcome("", true)) == SubmissionVerdict::time_limit_exceeded);
}

TEST_CASE("a memory verdict names which of the two limits was exceeded") {
  auto used_over = outcome("OK");
  used_over.meta["max-rss"] = "307200";
  const auto used = cms::judge::memory_verdict(used_over, 256 * 1024, 512 * 1024);
  REQUIRE(used.has_value());
  REQUIRE(used->has_value());
  CHECK((*used)->verdict == SubmissionVerdict::memory_limit_exceeded);
  CHECK((*used)->detail.find("used memory") != std::string::npos);
  CHECK((*used)->detail.find("300 MB") != std::string::npos);
  CHECK((*used)->detail.find("reserved") == std::string::npos);

  const auto reserved = cms::judge::memory_verdict(outcome("ML"), 256 * 1024, 512 * 1024);
  REQUIRE(reserved.has_value());
  REQUIRE(reserved->has_value());
  CHECK((*reserved)->verdict == SubmissionVerdict::memory_limit_exceeded);
  CHECK((*reserved)->detail.find("reserved memory") != std::string::npos);
  CHECK((*reserved)->detail.find("512 MB") != std::string::npos);
  CHECK((*reserved)->detail.find("used") == std::string::npos);
}

TEST_CASE("a run inside both memory limits is left to the checker") {
  auto inside = outcome("OK");
  inside.meta["max-rss"] = "1024";
  const auto verdict = cms::judge::memory_verdict(inside, 256 * 1024, 512 * 1024);
  REQUIRE(verdict.has_value());
  CHECK(!verdict->has_value());
  // Another status owns its own verdict; memory has nothing to add.
  const auto timeout = cms::judge::memory_verdict(outcome("TO"), 256 * 1024, 512 * 1024);
  REQUIRE(timeout.has_value());
  CHECK(!timeout->has_value());
}

TEST_CASE("a clean run with no readable peak memory is a refusal, never a pass") {
  const auto absent = cms::judge::memory_verdict(outcome("OK"), 256 * 1024, 512 * 1024);
  REQUIRE(!absent.has_value());
  CHECK(absent.error().message.find("no peak resident memory") != std::string::npos);

  auto garbage = outcome("OK");
  garbage.meta["max-rss"] = "lots";
  const auto unreadable = cms::judge::memory_verdict(garbage, 256 * 1024, 512 * 1024);
  REQUIRE(!unreadable.has_value());
  CHECK(unreadable.error().message.find("cannot read") != std::string::npos);
}

TEST_CASE("a clean exit without a status line is a clean run, as the real sandbox reports it") {
  auto clean = outcome("");
  clean.meta["exitcode"] = "0";
  CHECK(!sandbox_of(clean).has_value());

  auto failed = outcome("");
  failed.meta["exitcode"] = "1";
  CHECK(sandbox_of(failed) == SubmissionVerdict::runtime_error);

  auto killed = outcome("");
  killed.meta["killed"] = "1";
  CHECK(sandbox_of(killed) == SubmissionVerdict::time_limit_exceeded);
}

TEST_CASE("a sandbox that failed is a refusal, not a verdict") {
  CHECK(!cms::judge::sandbox_verdict(outcome("XX")).has_value());
  CHECK(!cms::judge::sandbox_verdict(outcome("")).has_value());
}

TEST_CASE("a compile failure is a compile_error verdict") {
  CHECK(cms::judge::compile_verdict(outcome("RE")) == SubmissionVerdict::compile_error);
  CHECK(cms::judge::compile_verdict(outcome("TO")) == SubmissionVerdict::compile_error);
  CHECK(cms::judge::compile_verdict(outcome("", true)) == SubmissionVerdict::compile_error);
  CHECK(!cms::judge::compile_verdict(outcome("OK")).has_value());
}

TEST_CASE("a wrong answer is never accepted") {
  const auto verdict = cms::judge::checker_verdict(cms::judge::Verdict::wrong_answer);
  CHECK(verdict == SubmissionVerdict::wrong_answer);
  CHECK(cms::judge::database_verdict(verdict) == "wrong_answer");
  CHECK(cms::judge::database_verdict(verdict) != "ok");
  CHECK(cms::judge::database_verdict(cms::judge::checker_verdict(cms::judge::Verdict::ok)) == "ok");
}

TEST_CASE("a failed checker is the checker's verdict, not a pass") {
  const auto verdict = cms::judge::checker_verdict(cms::judge::Verdict::check_failed);
  CHECK(verdict == SubmissionVerdict::checker_failed);
  CHECK(cms::judge::database_verdict(verdict) == "check_failed");
  CHECK(cms::judge::checker_verdict(cms::judge::Verdict::wrong_format) ==
        SubmissionVerdict::wrong_format);
  CHECK(cms::judge::checker_verdict(cms::judge::Verdict::partially_correct) ==
        SubmissionVerdict::partially_correct);
  CHECK(cms::judge::checker_verdict(cms::judge::Verdict::failed) == SubmissionVerdict::failed);
}

TEST_CASE("the database spelling covers every verdict") {
  CHECK(cms::judge::database_verdict(SubmissionVerdict::accepted) == "ok");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::wrong_answer) == "wrong_answer");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::wrong_format) == "wrong_format");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::partially_correct) == "partially_correct");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::compile_error) == "failed");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::runtime_error) == "failed");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::time_limit_exceeded) == "failed");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::memory_limit_exceeded) == "failed");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::checker_failed) == "check_failed");
  CHECK(cms::judge::database_verdict(SubmissionVerdict::failed) == "failed");
}

TEST_CASE("a task's standard wins over the site's and an unknown one is refused by name",
          "[judge][standard]") {
  // The task declares one, so the setting cannot change it, and the compiler receives exactly that argument.
  const auto from_task = cms::judge::resolve_cpp_standard("gnu++20", "gnu++17");
  REQUIRE(from_task.has_value());
  CHECK(*from_task == "gnu++17");
  auto task = cms::judge::TaskRun{};
  task.cpp_standard = *from_task;
  CHECK(cms::judge::compile_arguments(task).front() == "-std=gnu++17");

  // The task declares none, so the site's value is what the compiler sees.
  const auto from_site = cms::judge::resolve_cpp_standard("gnu++20", "");
  REQUIRE(from_site.has_value());
  task.cpp_standard = *from_site;
  CHECK(cms::judge::compile_arguments(task).front() == "-std=gnu++20");

  // A value outside the accepted list is refused by name, before any argument exists.
  const auto unknown = cms::judge::resolve_cpp_standard("c++99", "");
  REQUIRE(!unknown.has_value());
  CHECK(unknown.error().code == cms::ErrorCode::invalid_argument);
  CHECK(unknown.error().message.find("c++99") != std::string::npos);

  // Neither level naming one is a damaged site, not a silent default: the message names the setting.
  const auto missing = cms::judge::resolve_cpp_standard("", "");
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("judge.cpp_standard") != std::string::npos);

  // The accepted list is one declaration, and every member compiles a task without a refusal.
  for (const auto accepted : cms::judge::k_cpp_standards) {
    const auto chosen = cms::judge::resolve_cpp_standard(std::string{accepted}, "");
    REQUIRE(chosen.has_value());
    CHECK(*chosen == accepted);
  }
}

TEST_CASE("a task's verdict detail wins over the site's, and an unknown level is refused by name",
          "[judge][verdict-detail]") {
  const auto from_task = cms::judge::resolve_verdict_detail("1", "4");
  REQUIRE(from_task.has_value());
  CHECK(*from_task == cms::judge::VerdictDetail::failing_case_data);

  const auto from_site = cms::judge::resolve_verdict_detail("2", "");
  REQUIRE(from_site.has_value());
  CHECK(*from_site == cms::judge::VerdictDetail::failing_case);

  const auto unknown = cms::judge::resolve_verdict_detail("5", "");
  REQUIRE(!unknown.has_value());
  CHECK(unknown.error().code == cms::ErrorCode::invalid_argument);
  CHECK(unknown.error().message.find("5") != std::string::npos);

  const auto missing = cms::judge::resolve_verdict_detail("", "");
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("judge.verdict_detail") != std::string::npos);

  for (const auto accepted : cms::judge::k_verdict_detail_levels) {
    const auto chosen = cms::judge::resolve_verdict_detail(std::string{accepted}, "");
    REQUIRE(chosen.has_value());
    CHECK(cms::judge::verdict_detail_name(*chosen) == accepted);
  }
}

TEST_CASE("the four levels add one fact at a time, and only the last carries case data",
          "[judge][verdict-detail]") {
  const auto failure = cms::judge::FailingCase{.number = 2,
                                               .runtime = "31 ms",
                                               .reason = {},
                                               .input = "4 7\n",
                                               .expected = "11\n",
                                               .actual = "12\n"};
  const auto verdict = cms::judge::SubmissionVerdict::wrong_answer;

  const auto word =
      cms::judge::failing_case_detail(cms::judge::VerdictDetail::verdict_only, verdict, failure);
  CHECK(word == "wrong_answer");

  const auto named =
      cms::judge::failing_case_detail(cms::judge::VerdictDetail::failing_case, verdict, failure);
  CHECK(named.find("case 2") != std::string::npos);
  CHECK(named.find("31 ms") == std::string::npos);
  CHECK(named.find("4 7") == std::string::npos);
  CHECK(named.find("11") == std::string::npos);

  const auto timed = cms::judge::failing_case_detail(cms::judge::VerdictDetail::failing_case_runtime,
                                                     verdict, failure);
  CHECK(timed.find("case 2") != std::string::npos);
  CHECK(timed.find("31 ms") != std::string::npos);
  CHECK(timed.find("4 7") == std::string::npos);

  const auto data = cms::judge::failing_case_detail(cms::judge::VerdictDetail::failing_case_data,
                                                    verdict, failure);
  CHECK(data.find("case 2") != std::string::npos);
  CHECK(data.find("31 ms") != std::string::npos);
  CHECK(data.find("input: 4 7") != std::string::npos);
  CHECK(data.find("expected: 11") != std::string::npos);
  CHECK(data.find("actual: 12") != std::string::npos);
}

TEST_CASE("a long case input is cut, the detail stays bounded, and the cut is said",
          "[judge][verdict-detail]") {
  const auto long_text = std::string(5000, 'x');
  const auto failure = cms::judge::FailingCase{.number = 1,
                                               .runtime = "10 ms",
                                               .reason = {},
                                               .input = long_text,
                                               .expected = long_text,
                                               .actual = long_text};
  const auto detail = cms::judge::failing_case_detail(cms::judge::VerdictDetail::failing_case_data,
                                                      cms::judge::SubmissionVerdict::wrong_answer,
                                                      failure);
  CHECK(detail.size() < 2000);
  CHECK(detail.find("cut") != std::string::npos);
  CHECK(detail.find(std::string(401, 'x')) == std::string::npos);
  CHECK(detail.find(std::string(400, 'x')) != std::string::npos);
}

TEST_CASE("a compile reason is hidden at level one and shown above it", "[judge][verdict-detail]") {
  const auto hidden = cms::judge::verdict_detail_with_reason(
      cms::judge::VerdictDetail::verdict_only, cms::judge::SubmissionVerdict::compile_error,
      "main.cpp:1: error: expected ';'");
  CHECK(hidden == "compile_error");

  const auto shown = cms::judge::verdict_detail_with_reason(
      cms::judge::VerdictDetail::failing_case, cms::judge::SubmissionVerdict::compile_error,
      "main.cpp:1: error: expected ';'");
  CHECK(shown.find("compile_error: main.cpp:1") != std::string::npos);
}
