#include <cms/submission/event_stream.hpp>
#include <cms/submission/outbox_relay.hpp>
#include <cms/submission/scoring.hpp>
#include <cms/submission/submission_store.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/db/pg_pool.hpp>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

constexpr std::string_view TRACEPARENT =
    "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";

using cms::judge::wire::Verdict;

auto make_learner(std::string_view id, bool with_grade = true, bool with_read = true)
    -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::learner;
  if (with_read) {
    actor.effective_caps.grant(cms::authz::Capability::submission_read);
  }
  if (with_grade) {
    actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  }
  return actor;
}

auto make_service(std::string_view name, bool with_read = true, bool with_grade = true,
                  bool with_user_write = false) -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = "01950000-0000-7000-8000-0000000000f1";
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = std::string{name};
  if (with_read) {
    actor.effective_caps.grant(cms::authz::Capability::submission_read);
  }
  if (with_grade) {
    actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  }
  if (with_user_write) {
    actor.effective_caps.grant(cms::authz::Capability::user_write);
  }
  return actor;
}

auto make_teacher(std::string_view id, bool with_grade = false, bool with_read = true,
                  bool with_user_write = false) -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::teacher;
  if (with_read) {
    actor.effective_caps.grant(cms::authz::Capability::submission_read);
  }
  if (with_grade) {
    actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  }
  if (with_user_write) {
    actor.effective_caps.grant(cms::authz::Capability::user_write);
  }
  return actor;
}

auto make_admin(std::string_view id, bool with_user_write = true) -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::admin;
  actor.effective_caps.grant(cms::authz::Capability::submission_read);
  actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  if (with_user_write) {
    actor.effective_caps.grant(cms::authz::Capability::user_write);
  }
  return actor;
}

auto make_filter(std::int32_t page_size = 0) -> cms::submission::ListSubmissionsFilter {
  auto filter = cms::submission::ListSubmissionsFilter{};
  if (page_size > 0) {
    filter.page_size = page_size;
  }
  return filter;
}

auto ok_result(std::int32_t subtask, std::int32_t ordinal, double fraction = 1.0)
    -> cms::submission::TestCaseResult {
  return cms::submission::TestCaseResult{.subtask_position = subtask,
                                         .test_ordinal = ordinal,
                                         .verdict = Verdict::ok,
                                         .time_ms = 5,
                                         .memory_kb = 100,
                                         .score_fraction = fraction,
                                         .checker_message = "ok"};
}

auto failed_result(std::int32_t subtask, std::int32_t ordinal, Verdict verdict,
                   std::string message = "failed") -> cms::submission::TestCaseResult {
  return cms::submission::TestCaseResult{.subtask_position = subtask,
                                         .test_ordinal = ordinal,
                                         .verdict = verdict,
                                         .time_ms = 5,
                                         .memory_kb = 100,
                                         .score_fraction = 0.0,
                                         .checker_message = std::move(message)};
}

void test_source_cap_and_tokens() {
  using namespace cms::submission;
  expect(validate_source_size(0).has_value(), "zero-byte source accepted");
  expect(validate_source_size(MAX_SOURCE_BYTES).has_value(), "exactly 1 MiB source accepted");
  const auto over = validate_source_size(MAX_SOURCE_BYTES + 1);
  expect(!over.has_value() && over.error().code == cms::ErrorCode::invalid_argument,
         "source over 1 MiB rejected");
  expect(scoring_mode_token(cms::judge::wire::ScoringMode::best_per_subtask) ==
             "best_per_subtask",
         "default scoring mode token is IOI best per subtask");
  expect(parse_scoring_mode("best_single_submission").value() ==
             cms::judge::wire::ScoringMode::best_single_submission,
         "best-single-submission token parses");
  expect(parse_scoring_mode("binary").value() == cms::judge::wire::ScoringMode::binary,
         "binary token parses");
  expect(!parse_scoring_mode("unknown").has_value(), "unknown scoring mode rejected");
  expect(parse_submission_status("system_failed").value() == SubmissionStatus::system_failed,
         "system_failed status token parses");
  expect(!parse_submission_status("done").has_value(), "unknown status rejected");
}

void test_weights_json() {
  using namespace cms::submission;
  const auto empty = parse_subtask_weights_json("{}");
  expect(empty.has_value() && empty->empty(), "empty weights object parses");
  const auto weighted = parse_subtask_weights_json("{\"1\": 2, \"2\": 0.5, \"0\": 1e1}");
  expect(weighted.has_value() && weighted->at(1) == 2.0 && weighted->at(2) == 0.5 &&
             weighted->at(0) == 10.0,
         "weighted subtasks JSON parses numbers");
  if (weighted.has_value()) {
    expect(format_subtask_weights_json(*weighted) == "{\"0\":10,\"1\":2,\"2\":0.5}",
           "weights serialize canonically with sorted keys");
  }
  expect(!parse_subtask_weights_json("{\"1\": 0}").has_value(), "zero weight rejected");
  expect(!parse_subtask_weights_json("{\"1\": -2}").has_value(), "negative weight rejected");
  expect(!parse_subtask_weights_json("{\"1\": 2, \"1\": 3}").has_value(), "duplicate weight rejected");
  expect(!parse_subtask_weights_json("{\"01\": 2}").has_value(), "leading-zero position rejected");
  expect(!parse_subtask_weights_json("{\"x\": 2}").has_value(), "non-numeric position rejected");
  expect(!parse_subtask_weights_json("[1,2]").has_value(), "non-object weights rejected");
  expect(!parse_subtask_weights_json("{\"1\": 2} trailing").has_value(), "trailing data rejected");
  expect(!parse_subtask_weights_json("{\"1025\": 2}").has_value(), "out-of-range position rejected");
}

void test_scoring_modes() {
  using namespace cms::submission;
  const std::vector<SubtaskSpec> subtasks{
      SubtaskSpec{.position = 0, .max_points = 50.0, .depends_on_positions = {}},
      SubtaskSpec{.position = 1, .max_points = 50.0, .depends_on_positions = {0}},
  };
  const std::vector<TestCaseResult> all_ok{ok_result(0, 1), ok_result(0, 2), ok_result(1, 1),
                                           ok_result(1, 2)};
  const auto policy = ScoringPolicy{};
  const auto full = score_run(policy, subtasks, all_ok);
  expect(full.has_value() && full->total_score == 100.0 && full->max_score == 100.0 &&
             full->verdict == Verdict::ok && full->subtasks.size() == 2 &&
             !full->subtasks[0].short_circuited,
         "default IOI best-per-subtask gives full points when all tests pass");

  const std::vector<TestCaseResult> fail_fast{
      failed_result(0, 1, Verdict::wrong_answer, "first failure"),
      failed_result(0, 2, Verdict::wrong_answer, "later failure"),
      ok_result(1, 1),
  };
  const auto short_result = score_run(policy, subtasks, fail_fast);
  expect(short_result.has_value() && short_result->subtasks[0].testcases.size() == 1 &&
             short_result->subtasks[0].short_circuited &&
             short_result->subtasks[0].aggregate_verdict == Verdict::wrong_answer &&
             short_result->subtasks[1].short_circuited &&
             short_result->subtasks[1].earned_points == 0.0 &&
             short_result->total_score == 0.0 && short_result->verdict == Verdict::wrong_answer,
         "fail-fast stops at first failing test and skips dependent subtasks");

  auto no_fail_fast = policy;
  no_fail_fast.fail_fast_subtask = false;
  const auto full_run = score_run(no_fail_fast, subtasks, fail_fast);
  expect(full_run.has_value() && full_run->subtasks[0].testcases.size() == 2 &&
             !full_run->subtasks[0].short_circuited && full_run->verdict == Verdict::wrong_answer,
         "fail-fast toggle keeps every test in the subtask");

  auto weighted = policy;
  weighted.subtask_weights = {{0, 2.0}, {1, 1.0}};
  const auto weighted_run = score_run(weighted, subtasks, all_ok);
  expect(weighted_run.has_value() && weighted_run->max_score == 150.0 &&
             weighted_run->total_score == 150.0,
         "weighted subtasks scale effective points");

  auto binary = policy;
  binary.mode = cms::judge::wire::ScoringMode::binary;
  const auto binary_full = score_run(binary, subtasks, all_ok);
  expect(binary_full.has_value() && binary_full->total_score == 100.0 &&
             binary_full->verdict == Verdict::ok,
         "binary mode awards full score only when every subtask passes");
  const auto binary_failed = score_run(binary, subtasks, fail_fast);
  expect(binary_failed.has_value() && binary_failed->total_score == 0.0 &&
             binary_failed->verdict == Verdict::wrong_answer,
         "binary mode awards zero on any failure");

  const std::vector<SubtaskSpec> independent{
      SubtaskSpec{.position = 0, .max_points = 50.0, .depends_on_positions = {}},
      SubtaskSpec{.position = 1, .max_points = 50.0, .depends_on_positions = {}},
  };
  const std::vector<TestCaseResult> partial{ok_result(0, 1, 0.5), ok_result(1, 1)};
  const auto partial_run = score_run(policy, independent, partial);
  expect(partial_run.has_value() && partial_run->total_score == 75.0 &&
             partial_run->subtasks[0].aggregate_verdict == Verdict::partially_correct &&
             partial_run->verdict == Verdict::partially_correct,
         "partial test score scales subtask points");

  const std::vector<TestCaseResult> diagnostics{
      failed_result(0, 1, Verdict::wrong_answer, "first message"),
      failed_result(0, 2, Verdict::wrong_answer, "second message"),
      ok_result(1, 1),
  };
  auto diagnostics_policy = policy;
  diagnostics_policy.fail_fast_subtask = false;
  const auto hidden = score_run(diagnostics_policy, subtasks, diagnostics);
  expect(hidden.has_value() && hidden->subtasks[0].testcases.size() == 2 &&
             hidden->subtasks[0].testcases[0].checker_message == "first message" &&
             hidden->subtasks[0].testcases[1].checker_message.empty(),
         "default diagnostics expose only the first failing test message");
  diagnostics_policy.expose_full_test_diagnostics = true;
  const auto exposed = score_run(diagnostics_policy, subtasks, diagnostics);
  expect(exposed.has_value() && exposed->subtasks[0].testcases[0].checker_message ==
                                     "first message" &&
             exposed->subtasks[0].testcases[1].checker_message == "second message",
         "full-test diagnostics toggle keeps every checker message");

  const std::vector<SubtaskSpec> single{SubtaskSpec{.position = 0, .max_points = 100.0, .depends_on_positions = {}}};
  const std::vector<TestCaseResult> duplicate{ok_result(0, 1), ok_result(0, 1)};
  expect(!score_run(policy, single, duplicate).has_value(), "duplicate testcase result rejected");
  const std::vector<TestCaseResult> unknown{ok_result(9, 1)};
  expect(!score_run(policy, single, unknown).has_value(), "unknown subtask result rejected");
  auto bad_weight = policy;
  bad_weight.subtask_weights = {{7, 1.0}};
  const std::vector<TestCaseResult> one_ok{ok_result(0, 1)};
  expect(!score_run(bad_weight, single, one_ok).has_value(),
         "weight for unknown subtask rejected");
  const std::vector<SubtaskSpec> cyclic{SubtaskSpec{.position = 0,
                                                    .max_points = 10.0,
                                                    .depends_on_positions = {0}}};
  expect(!score_run(policy, cyclic, {}).has_value(), "self dependency rejected");
  const std::vector<SubtaskSpec> dangling{SubtaskSpec{.position = 1,
                                                      .max_points = 10.0,
                                                      .depends_on_positions = {0}}};
  expect(!score_run(policy, dangling, {}).has_value(), "dependency on unknown subtask rejected");
  const std::vector<SubtaskSpec> forward{
      SubtaskSpec{.position = 0, .max_points = 10.0, .depends_on_positions = {1}},
      SubtaskSpec{.position = 1, .max_points = 10.0, .depends_on_positions = {}}};
  expect(!score_run(policy, forward, {}).has_value(), "forward dependency rejected");
  const std::vector<SubtaskSpec> duplicate_dependency{
      SubtaskSpec{.position = 0, .max_points = 10.0, .depends_on_positions = {}},
      SubtaskSpec{.position = 1, .max_points = 10.0, .depends_on_positions = {0, 0}}};
  expect(!score_run(policy, duplicate_dependency, {}).has_value(),
         "duplicate dependency rejected");
  expect(!score_run(policy, {}, {}).has_value(), "task with no subtasks rejected");
}

void test_best_single_and_mode_aggregation() {
  using namespace cms::submission;
  auto run_a = RunScore{};
  run_a.subtasks.push_back(SubtaskScore{.subtask_position = 0,
                                        .earned_points = 20.0,
                                        .max_points = 50.0,
                                        .aggregate_verdict = Verdict::wrong_answer,
                                        .short_circuited = false,
                                        .testcases = {}});
  run_a.subtasks.push_back(SubtaskScore{.subtask_position = 1,
                                        .earned_points = 50.0,
                                        .max_points = 50.0,
                                        .aggregate_verdict = Verdict::ok,
                                        .short_circuited = false,
                                        .testcases = {}});
  run_a.total_score = 70.0;
  run_a.max_score = 100.0;
  run_a.verdict = Verdict::wrong_answer;
  auto run_b = run_a;
  run_b.subtasks[0].earned_points = 50.0;
  run_b.subtasks[0].aggregate_verdict = Verdict::ok;
  run_b.subtasks[1].earned_points = 10.0;
  run_b.total_score = 60.0;
  const std::vector<RunScore> runs{run_a, run_b};
  const auto best_single = select_best_single_submission(runs);
  expect(best_single.has_value() && *best_single == 0, "best-single selects the highest total run");
  const auto merged = apply_mode_to_runs(ScoringPolicy{}, runs);
  expect(merged.has_value() && merged->total_score == 100.0 &&
             merged->subtasks[0].earned_points == 50.0 &&
             merged->subtasks[1].earned_points == 50.0,
         "best-per-subtask merges the best earned points per subtask across runs");
  auto binary = ScoringPolicy{};
  binary.mode = cms::judge::wire::ScoringMode::binary;
  const auto binary_merged = apply_mode_to_runs(binary, runs);
  expect(binary_merged.has_value() && binary_merged->total_score == 0.0,
         "binary mode zeros runs that are not fully solved");
  expect(!apply_mode_to_runs(ScoringPolicy{}, {}).has_value(),
         "empty run list yields nothing");
}

class FakeOwnerResolver : public cms::submission::SubmissionOwnerResolver {
 public:
  std::map<std::string, std::string> owners;

  auto owner_of(std::string_view submission_id) const -> cms::Result<std::string> override {
    const auto found = owners.find(std::string{submission_id});
    if (found == owners.end()) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found, "no owner"));
    }
    return found->second;
  }
};

class FakeDiagnostics : public cms::submission::DiagnosticsVisibility {
 public:
  bool expose{false};
  bool fail{false};

  auto expose_full_test_diagnostics(std::string_view) const -> cms::Result<bool> override {
    if (fail) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "policy lookup failed"));
    }
    return expose;
  }
};

void test_event_stream() {
  using namespace cms::submission;
  using namespace cms::judge::wire;
  auto event = JudgeEvent{};
  event.job_id = "job-1";
  event.job_kind = JudgeJobKind::submission;
  event.submission_id = "submission-a";
  event.run_id = "01950000-0000-7000-8000-000000000003";
  event.event_seq = 3;
  event.event_kind = JudgeEventKind::test_finished;
  event.subtask_position = 1;
  event.test_ordinal = 2;
  event.verdict = Verdict::wrong_answer;
  event.score_fraction = 0.0;
  event.message = "line \"quoted\"\nnext";
  event.compiler_output = std::string(70 * 1024, 'c');
  const auto frame = judge_event_to_sse_frame(event);
  expect(frame.event == "test" && frame.id == "job-1:3", "SSE frame event name and id");
  expect(frame.data.find("\"verdict\":\"wrong_answer\"") != std::string::npos &&
             frame.data.find("\\\"quoted\\\"") != std::string::npos &&
             frame.data.find("\\n") != std::string::npos,
         "SSE data is proper JSON with escaped message");
  expect(frame.data.find(std::string(70 * 1024, 'c')) == std::string::npos,
         "compiler output is capped in SSE frame");
  expect(sse_event_name(JudgeEventKind::run_finished) == "run" &&
             sse_event_name(JudgeEventKind::system_failed) == "system_failed",
         "SSE event names map all kinds");

  const auto learner = make_learner("learner-a");
  const auto other_learner = make_learner("learner-b");
  const auto service = make_service("submission");
  auto owners = FakeOwnerResolver{};
  owners.owners["submission-a"] = "learner-a";
  auto broker = SseBroker{owners};
  auto received = std::vector<SseFrame>{};
  auto other_received = std::vector<SseFrame>{};
  const auto own_sub = broker.subscribe(learner, "job-1", "submission-a",
                                        [&received](const SseFrame& item) { received.push_back(item); });
  const auto other_sub = broker.subscribe(other_learner, "job-1", "submission-a",
                                          [&other_received](const SseFrame& item) {
                                            other_received.push_back(item);
                                          });
  expect(own_sub.has_value(), "learner may subscribe to their own submission");
  expect(!other_sub.has_value() && other_sub.error().code == cms::ErrorCode::permission_denied,
         "learner may not subscribe to another learner's submission");
  auto no_read = make_learner("learner-c", true, false);
  expect(!broker.subscribe(no_read, "job-1", "submission-a", nullptr).has_value(),
         "subscription requires submission:read");
  auto service_sub = broker.subscribe(service, "job-1", "submission-a",
                                      [&received](const SseFrame& item) { received.push_back(item); });
  expect(service_sub.has_value(), "service actor may subscribe with submission:read");
  const auto published = broker.publish(event);
  expect(published.has_value() && *published == 2 && received.size() == 2 &&
             other_received.empty(),
         "broker delivers only to the owner and privileged subscribers");
  auto teacher_owner = make_teacher("learner-a");
  auto teacher_foreign = make_teacher("teacher-b");
  const auto teacher_sub = broker.subscribe(teacher_owner, "job-1", "submission-a", nullptr);
  expect(teacher_sub.has_value(), "teacher may subscribe to their own submission");
  const auto foreign_teacher_sub =
      broker.subscribe(teacher_foreign, "job-1", "submission-a", nullptr);
  expect(!foreign_teacher_sub.has_value() &&
             foreign_teacher_sub.error().code == cms::ErrorCode::permission_denied,
         "teacher may not subscribe to another principal's submission");
  if (teacher_sub.has_value()) {
    broker.unsubscribe(*teacher_sub);
  }
  auto throw_sub = broker.subscribe(service, "job-1", "submission-a",
                                    [](const SseFrame&) { throw std::runtime_error("listener"); });
  auto healthy_received = 0;
  auto healthy_sub = broker.subscribe(service, "job-1", "submission-a",
                                      [&healthy_received](const SseFrame&) { ++healthy_received; });
  const auto isolated = broker.publish(event);
  expect(isolated.has_value() && healthy_received == 1 &&
             broker.listener_failures() >= 1,
         "a throwing SSE listener is isolated from healthy listeners");
  broker.unsubscribe(*own_sub);
  broker.unsubscribe(*service_sub);
  broker.unsubscribe(*throw_sub);
  broker.unsubscribe(*healthy_sub);
  expect(broker.subscription_count() == 0, "subscriptions are removed");

  auto ingest_owners = FakeOwnerResolver{};
  ingest_owners.owners["submission-a"] = "learner-a";
  auto ingest_broker = SseBroker{ingest_owners};
  auto ingest_received = 0;
  const auto ingest_sub = ingest_broker.subscribe(
      learner, "job-1", "submission-a", [&ingest_received](const SseFrame&) { ++ingest_received; });
  expect(ingest_sub.has_value(), "owner subscription for event ingest created");
  auto hidden = FakeDiagnostics{};
  auto ingest = EventIngest{ingest_broker, hidden};
  auto ingest_event = JudgeEvent{};
  ingest_event.job_id = "job-1";
  ingest_event.job_kind = JudgeJobKind::submission;
  ingest_event.submission_id = "submission-a";
  ingest_event.run_id = event.run_id;
  ingest_event.event_seq = 1;
  ingest_event.event_kind = JudgeEventKind::test_finished;
  ingest_event.subtask_position = 0;
  ingest_event.test_ordinal = 1;
  ingest_event.verdict = Verdict::wrong_answer;
  ingest_event.message = "first secret";
  const auto payload = encode_judge_event(ingest_event);
  const auto subject = build_judge_event_subject(JudgeJobKind::submission, "job-1");
  auto outcome = ingest.ingest(service, subject.value(), payload);
  expect(outcome.has_value() && !outcome->ignored && outcome->delivered == 1 &&
             outcome->frame.data.find("first secret") != std::string::npos &&
             ingest_received == 1,
         "EventIngest maps subject and payload and keeps the first failing message");
  auto second_event = ingest_event;
  second_event.event_seq = 2;
  second_event.test_ordinal = 2;
  second_event.message = "second secret";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(second_event));
  expect(outcome.has_value() && outcome->frame.data.find("second secret") == std::string::npos,
         "hidden diagnostics mask later failing messages in SSE frames");
  auto ok_event = ingest_event;
  ok_event.event_seq = 3;
  ok_event.test_ordinal = 1;
  ok_event.verdict = Verdict::ok;
  ok_event.message = "ok detail";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(ok_event));
  expect(outcome.has_value() && outcome->frame.data.find("ok detail") == std::string::npos,
         "hidden diagnostics mask ok-test messages in SSE frames");
  auto stale_event = ingest_event;
  stale_event.event_seq = 2;
  stale_event.message = "replayed";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(stale_event));
  expect(outcome.has_value() && outcome->ignored && outcome->delivered == 0,
         "stale event_seq is ignored");
  auto run_event = ingest_event;
  run_event.event_kind = JudgeEventKind::run_finished;
  run_event.event_seq = 4;
  run_event.verdict = Verdict::wrong_answer;
  run_event.message = "run detail";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(run_event));
  expect(outcome.has_value() && outcome->frame.data.find("run detail") == std::string::npos,
         "hidden diagnostics mask run_finished messages in SSE frames");
  auto certify_event = ingest_event;
  certify_event.job_kind = JudgeJobKind::certification;
  const auto certify_payload = encode_judge_event(certify_event);
  outcome = ingest.ingest(service, "cms.judge.events.certify.job-1", certify_payload);
  expect(outcome.has_value() && outcome->ignored && outcome->delivered == 0 &&
             ingest_received >= 4,
         "non-submission job-kind events are dropped by submission ingest");
  expect(!ingest.ingest(learner, subject.value(), payload).has_value(),
         "learner actor may not ingest judge events");
  hidden.expose = true;
  auto visible_event = ingest_event;
  visible_event.event_seq = 5;
  visible_event.message = "visible secret";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(visible_event));
  expect(outcome.has_value() && outcome->frame.data.find("visible secret") != std::string::npos,
         "full diagnostics exposure keeps messages in SSE frames");
  hidden.expose = false;
  hidden.fail = true;
  auto error_event = ingest_event;
  error_event.event_seq = 6;
  error_event.message = "failure secret";
  outcome = ingest.ingest(service, subject.value(), encode_judge_event(error_event));
  expect(outcome.has_value() && outcome->frame.data.find("failure secret") == std::string::npos,
         "diagnostics visibility lookup failure hides messages fail-closed");
}

class FakeSourceStore : public cms::submission::SourceObjectStore {
 public:
  struct Write {
    std::string bucket;
    std::string key;
    std::string bytes;
    std::string sha256_hex;
  };
  std::vector<Write> writes;
  bool fail_next{false};

  auto write_source(std::string_view bucket, std::string_view key, std::string_view bytes,
                    std::string_view sha256_hex) -> cms::Result<void> override {
    if (fail_next) {
      fail_next = false;
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::unavailable, "injected source store failure"));
    }
    writes.push_back(Write{std::string{bucket}, std::string{key}, std::string{bytes},
                           std::string{sha256_hex}});
    return {};
  }
};

auto read_test_varint(std::span<const std::byte> data, std::size_t& pos)
    -> std::optional<std::uint64_t> {
  std::uint64_t value = 0;
  unsigned shift = 0;
  while (pos < data.size() && shift <= 63U) {
    const auto byte = static_cast<unsigned char>(data[pos++]);
    value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
    if ((byte & 0x80U) == 0U) {
      return value;
    }
    shift += 7U;
  }
  return std::nullopt;
}

auto decode_source_delete_ref(std::span<const std::byte> payload)
    -> std::optional<cms::judge::wire::ObjectRef> {
  auto pos = std::size_t{0};
  auto object_bytes = std::span<const std::byte>{};
  while (pos < payload.size()) {
    auto tag = read_test_varint(payload, pos);
    if (!tag.has_value()) {
      return std::nullopt;
    }
    const auto field = static_cast<std::uint32_t>(*tag >> 3U);
    const auto wire = static_cast<unsigned>(*tag & 7U);
    if (wire == 2U) {
      auto len = read_test_varint(payload, pos);
      if (!len.has_value() || pos + *len > payload.size()) {
        return std::nullopt;
      }
      if (field == 3U) {
        object_bytes = payload.subspan(pos, static_cast<std::size_t>(*len));
      }
      pos += static_cast<std::size_t>(*len);
    } else if (wire == 0U) {
      if (!read_test_varint(payload, pos).has_value()) {
        return std::nullopt;
      }
    } else {
      return std::nullopt;
    }
  }
  if (object_bytes.empty()) {
    return std::nullopt;
  }
  auto ref = cms::judge::wire::ObjectRef{};
  auto inner_pos = std::size_t{0};
  while (inner_pos < object_bytes.size()) {
    auto tag = read_test_varint(object_bytes, inner_pos);
    if (!tag.has_value()) {
      return std::nullopt;
    }
    const auto field = static_cast<std::uint32_t>(*tag >> 3U);
    const auto wire = static_cast<unsigned>(*tag & 7U);
    if (wire == 2U) {
      auto len = read_test_varint(object_bytes, inner_pos);
      if (!len.has_value() || inner_pos + *len > object_bytes.size()) {
        return std::nullopt;
      }
      auto text = std::string{
          reinterpret_cast<const char*>(object_bytes.data() + inner_pos),
          static_cast<std::size_t>(*len)};
      if (field == 1U) {
        ref.bucket = std::move(text);
      } else if (field == 2U) {
        ref.key = std::move(text);
      } else if (field == 3U) {
        ref.sha256_hex = std::move(text);
      }
      inner_pos += static_cast<std::size_t>(*len);
    } else if (wire == 0U) {
      auto value = read_test_varint(object_bytes, inner_pos);
      if (!value.has_value()) {
        return std::nullopt;
      }
      if (field == 4U) {
        ref.size_bytes = static_cast<std::int64_t>(*value);
      }
    } else {
      return std::nullopt;
    }
  }
  return ref;
}

class FakeBusPublisher : public cms::bus::BusPublisher {
 public:
  struct Published {
    std::string subject;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<std::uint8_t> payload;
  };
  std::vector<Published> published;
  bool fail_next{false};
  std::function<void()> on_publish;

  auto publish(std::string_view subject,
               std::span<const std::pair<std::string, std::string>> headers,
               std::span<const std::uint8_t> payload) -> cms::Result<void> override {
    if (fail_next) {
      fail_next = false;
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "broker down"));
    }
    if (on_publish) {
      on_publish();
    }
    published.push_back(Published{
        .subject = std::string{subject},
        .headers = std::vector<std::pair<std::string, std::string>>(headers.begin(), headers.end()),
        .payload = std::vector<std::uint8_t>(payload.begin(), payload.end()),
    });
    return {};
  }
};

auto sha256_hex_for_test(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  constexpr std::string_view HEX = "0123456789abcdef";
  auto out = std::string{};
  for (const auto byte : digest) {
    out.push_back(HEX[(static_cast<unsigned>(byte) >> 4U) & 0x0FU]);
    out.push_back(HEX[byte & 0x0FU]);
  }
  return out;
}

void test_live_postgres(std::string_view dsn) {
  using namespace cms::submission;
  using namespace cms::judge::wire;
  cms::db::PoolConfig pool_cfg;
  pool_cfg.dsn = std::string{dsn};
  pool_cfg.min_connections = 1;
  pool_cfg.max_connections = 4;
  pool_cfg.acquire_timeout_ms = 5000;
  pool_cfg.statement_timeout_ms = 5000;
  auto pool = cms::db::PgPool::create(pool_cfg);
  expect(pool.has_value(), "connect to live cms_submission PG pool");
  if (!pool.has_value()) {
    return;
  }
  auto source_store = FakeSourceStore{};
  auto store = SubmissionStore{**pool, source_store};
  const std::string learner1_id = "01950000-0000-7000-8000-0000000000a1";
  const std::string learner2_id = "01950000-0000-7000-8000-0000000000a2";
  const auto learner1 = make_learner(learner1_id);
  const auto learner2 = make_learner(learner2_id);
  const auto service = make_service("submission");
  const auto service_no_read = make_service("submission-no-read", false, true, false);
  const auto service_no_grade = make_service("submission-no-grade", true, false, false);
  const auto service_eraser = make_service("auth", true, true, true);
  const auto admin_eraser = make_admin("01950000-0000-7000-8000-0000000000d1", true);
  const auto learner_without_read = make_learner(learner1_id, false, false);

  auto input = CreateSubmissionInput{};
  input.idempotency_key = "sub-1";
  input.principal_id = learner1_id;
  input.task_ref = TaskVersionRef{.task_id = "sum-array", .task_version = 2};
  input.language = LanguageId::cpp17;
  input.source_bytes = "int main() { return 0; }\n";
  input.in_olympiad_window = true;
  input.grading.task_kind = TaskKind::batch;
  input.grading.checker_kind = CheckerKind::testlib;
  input.grading.task_archive_ref = ObjectRef{
      .bucket = "tasks", .key = "bundle.tar", .sha256_hex = std::string(64, 'a'), .size_bytes = 1024};
  input.request_id = "req-1";
  input.traceparent = std::string{TRACEPARENT};

  expect(!store.create_submission(learner_without_read, input).has_value(),
         "learner without submission:read cannot create");
  const auto foreign = store.create_submission(learner2, input);
  expect(!foreign.has_value() && foreign.error().code == cms::ErrorCode::permission_denied,
         "learner cannot create a submission for another principal");

  source_store.fail_next = true;
  auto failed_store = store.create_submission(learner1, input);
  expect(!failed_store.has_value() &&
             failed_store.error().code == cms::ErrorCode::unavailable,
         "source object write failure fails create closed");
  const auto initial_count = store.list_submissions(learner1, make_filter(50));
  expect(initial_count.has_value() && initial_count->submissions.empty(),
         "failed source write leaves no submission row");

  const auto created = store.create_submission(learner1, input);
  expect(created.has_value() && created->status == SubmissionStatus::queued,
         "create_submission succeeded with injected source store");
  if (!created.has_value()) {
    return;
  }
  expect(source_store.writes.size() == 1 &&
             source_store.writes[0].bucket == "submissions" &&
             source_store.writes[0].key == "submissions/" + created->submission_id + "/source" &&
             source_store.writes[0].bytes == input.source_bytes &&
             source_store.writes[0].sha256_hex == sha256_hex_for_test(input.source_bytes),
         "source bytes are written hash-addressed under the recorded bucket/key");
  const auto detail = store.get_submission(learner1, created->submission_id);
  expect(detail.has_value() && detail->runs.size() == 1 &&
             detail->submission.active_run_id.has_value() &&
             *detail->submission.active_run_id == created->run_id &&
             detail->submission.source_key == source_store.writes[0].key &&
             detail->submission.source_sha256 == source_store.writes[0].sha256_hex &&
             detail->submission.grading.task_kind == TaskKind::batch &&
             detail->submission.grading.checker_kind == CheckerKind::testlib &&
             detail->submission.grading.task_archive_ref.key == "bundle.tar" &&
             detail->submission.grading.time_limit_ms == DEFAULT_TIME_LIMIT_MS,
         "stored submission persists grading inputs and source reference");
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(created->run_id)};
    auto outbox = tx->exec_params(
        "SELECT payload_bytes FROM outbox_events"
        " WHERE aggregate_id = $1 AND subject = 'cms.judge.jobs.submission'",
        params);
    expect(outbox.has_value() && outbox->row_count() == 1, "JudgeJob outbox row exists");
    if (outbox.has_value() && outbox->row_count() == 1) {
      auto bytes = outbox->bytea(0, 0);
      if (bytes.has_value()) {
        const auto job = decode_judge_job(*bytes);
        expect(job.has_value() && job->job_id == created->run_id &&
                   job->task_kind == TaskKind::batch && job->checker_kind == CheckerKind::testlib &&
                   job->task_archive_ref.key == "bundle.tar" &&
                   job->task_archive_ref.size_bytes == 1024 &&
                   job->time_limit_ms == DEFAULT_TIME_LIMIT_MS,
               "outbox JudgeJob carries the persisted grading inputs");
      }
    }
  }

  auto replay_input = input;
  replay_input.request_id = "req-1-replay";
  const auto replay = store.create_submission(learner1, replay_input);
  expect(replay.has_value() && replay->submission_id == created->submission_id &&
             replay->run_id == created->run_id && source_store.writes.size() == 1,
         "idempotent replay ignores request metadata and does not rewrite the object");
  auto conflict_input = input;
  conflict_input.grading.memory_reserved_limit_mb = 513;
  const auto conflict = store.create_submission(learner1, conflict_input);
  expect(!conflict.has_value() && conflict.error().code == cms::ErrorCode::conflict,
         "changed memory_reserved_limit_mb conflicts on the same idempotency key");
  auto compile_conflict = input;
  compile_conflict.grading.compile_memory_limit_mb = 2048;
  const auto conflicting_compile = store.create_submission(learner1, compile_conflict);
  expect(!conflicting_compile.has_value() &&
             conflicting_compile.error().code == cms::ErrorCode::conflict,
         "changed compile_memory_limit_mb conflicts on the same idempotency key");
  auto oversize = input;
  oversize.idempotency_key = "sub-oversize";
  oversize.source_bytes.assign(MAX_SOURCE_BYTES + 1, 'a');
  expect(!store.create_submission(learner1, oversize).has_value(),
         "create rejects source over 1 MiB before writing the object store");
  auto bad_archive = input;
  bad_archive.idempotency_key = "sub-bad-archive";
  bad_archive.grading.task_archive_ref.sha256_hex = std::string(63, 'a');
  expect(!store.create_submission(learner1, bad_archive).has_value(),
         "malformed task archive reference rejected");
  auto zero_time = input;
  zero_time.idempotency_key = "sub-zero-time";
  zero_time.grading.time_limit_ms = 0;
  expect(!store.create_submission(learner1, zero_time).has_value(), "zero time limit rejected");

  const auto denied_get = store.get_submission(learner2, created->submission_id);
  expect(!denied_get.has_value() && denied_get.error().code == cms::ErrorCode::permission_denied,
         "other learner cannot read the submission");
  auto denied_filter = make_filter(10);
  denied_filter.principal_id = learner1_id;
  const auto denied_list = store.list_submissions(learner2, denied_filter);
  expect(!denied_list.has_value() &&
             denied_list.error().code == cms::ErrorCode::permission_denied,
         "learner cannot list another principal's submissions");
  const auto empty_list = store.list_submissions(learner2, make_filter(10));
  expect(empty_list.has_value() && empty_list->submissions.empty(),
         "learner list without filter is scoped to their own submissions");
  const auto no_read = store.get_submission(service_no_read, created->submission_id);
  expect(!no_read.has_value() && no_read.error().code == cms::ErrorCode::permission_denied,
         "service without submission:read is denied");
  expect(store.get_submission(service, created->submission_id).has_value(),
         "service with submission:read can read any submission");

  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    auto inserted = tx->exec_params(
        "INSERT INTO idempotency_keys ("
        "  caller_service, rpc_name, idempotency_key, response_ref, created_at, expires_at"
        ") VALUES ('submission', 'CreateSubmission', 'sub-expired-key', 'deadbeef:old',"
        "          now() - interval '2 hours', now() - interval '1 hour')",
        std::span<const cms::db::PgParam>{});
    expect(inserted.has_value(), "expired idempotency row seeded");
    expect(tx->commit().has_value(), "expired idempotency seed committed");
  }
  auto expired_input = input;
  expired_input.idempotency_key = "sub-expired-key";
  expired_input.source_bytes = "int main() { return 7; }\n";
  const auto expired = store.create_submission(learner1, expired_input);
  expect(expired.has_value() && expired->submission_id != created->submission_id,
         "expired idempotency key is ignored and replaced by a fresh request");

  auto learner_policy_input = SetScoringPolicyInput{};
  learner_policy_input.idempotency_key = "policy-learner";
  learner_policy_input.scope_kind = "task";
  learner_policy_input.scope_id = "sum-array";
  learner_policy_input.mode = ScoringMode::binary;
  learner_policy_input.request_id = "req-p";
  learner_policy_input.traceparent = std::string{TRACEPARENT};
  const auto learner_policy_bad = store.set_scoring_policy(learner1, learner_policy_input);
  expect(!learner_policy_bad.has_value() &&
             learner_policy_bad.error().code == cms::ErrorCode::permission_denied,
         "learner cannot set a scoring policy");
  auto no_grade_policy_input = learner_policy_input;
  no_grade_policy_input.idempotency_key = "policy-no-grade";
  const auto no_grade_policy =
      store.set_scoring_policy(service_no_grade, no_grade_policy_input);
  expect(!no_grade_policy.has_value() &&
             no_grade_policy.error().code == cms::ErrorCode::permission_denied,
         "service without submission:grade cannot set policies");

  auto policy_input = SetScoringPolicyInput{};
  policy_input.idempotency_key = "policy-weighted";
  policy_input.scope_kind = "task";
  policy_input.scope_id = "task-weighted";
  policy_input.mode = ScoringMode::best_per_subtask;
  policy_input.fail_fast_subtask = true;
  policy_input.expose_full_test_diagnostics = true;
  policy_input.subtask_weights_json = "{\"0\": 2, \"1\": 1}";
  policy_input.request_id = "req-p1";
  policy_input.traceparent = std::string{TRACEPARENT};
  const auto weighted_policy_id = store.set_scoring_policy(service, policy_input);
  expect(weighted_policy_id.has_value(), "task policy stored");
  auto policy_replay = policy_input;
  policy_replay.request_id = "req-p1-replay";
  policy_replay.traceparent =
      "00-11111111111111111111111111111111-2222222222222222-01";
  const auto policy_replay_id = store.set_scoring_policy(service, policy_replay);
  expect(policy_replay_id.has_value() && weighted_policy_id.has_value() &&
             *policy_replay_id == *weighted_policy_id,
         "SetScoringPolicy replay ignores request metadata");
  auto policy_conflict = policy_input;
  policy_conflict.subtask_weights_json = "{\"0\": 3}";
  const auto policy_conflict_res = store.set_scoring_policy(service, policy_conflict);
  expect(!policy_conflict_res.has_value() &&
             policy_conflict_res.error().code == cms::ErrorCode::conflict,
         "conflicting policy request conflicts");
  const auto resolved = store.resolve_scoring_policy(service, "task-weighted", "", "");
  expect(resolved.has_value() && resolved->mode == ScoringMode::best_per_subtask &&
             resolved->fail_fast_subtask && resolved->expose_full_test_diagnostics &&
             resolved->subtask_weights.at(0) == 2.0,
         "weighted policy resolves with weights and diagnostics toggle");
  const auto default_policy = store.resolve_scoring_policy(service, "no-policy-task", "", "");
  expect(default_policy.has_value() &&
             default_policy->mode == ScoringMode::best_per_subtask &&
             default_policy->fail_fast_subtask && !default_policy->expose_full_test_diagnostics,
         "unscoped task resolves to IOI default with fail-fast and hidden diagnostics");

  auto make_event_for = [](const std::string& submission_id, const std::string& run_id,
                           JudgeEventKind kind) {
    auto event = JudgeEvent{};
    event.job_id = run_id;
    event.job_kind = JudgeJobKind::submission;
    event.submission_id = submission_id;
    event.run_id = run_id;
    event.event_kind = kind;
    event.request_id = "req-judge";
    event.traceparent = std::string{TRACEPARENT};
    return event;
  };
  auto apply = [&](const JudgeEvent& event) {
    return store.apply_judge_event(service, event, "req-judge", TRACEPARENT);
  };
  const auto denied_apply = store.apply_judge_event(learner1, JudgeEvent{}, "req", TRACEPARENT);
  expect(!denied_apply.has_value() &&
             denied_apply.error().code == cms::ErrorCode::permission_denied,
         "learner cannot apply judge events");
  const auto denied_diag = store.load_run_diagnostics(learner2, created->run_id);
  expect(!denied_diag.has_value() && denied_diag.error().code == cms::ErrorCode::permission_denied,
         "other learner cannot read run diagnostics");

  auto weighted_input = input;
  weighted_input.idempotency_key = "sub-weighted";
  weighted_input.task_ref = TaskVersionRef{.task_id = "task-weighted", .task_version = 1};
  weighted_input.grading.task_archive_ref = ObjectRef{};
  const auto weighted_created = store.create_submission(learner1, weighted_input);
  expect(weighted_created.has_value(), "weighted-subtask submission created");
  if (weighted_created.has_value()) {
    const auto& sub_id = weighted_created->submission_id;
    const auto& run_id = weighted_created->run_id;
    auto event = make_event_for(sub_id, run_id, JudgeEventKind::compiling);
    expect(apply(event).value_or(false), "weighted: compiling event");
    event = make_event_for(sub_id, run_id, JudgeEventKind::test_finished);
    event.subtask_position = 0;
    event.test_ordinal = 1;
    event.verdict = Verdict::ok;
    event.score_fraction = 1.0;
    event.message = "ok";
    expect(apply(event).value_or(false), "weighted: sub0 test1 ok");
    event.test_ordinal = 2;
    expect(apply(event).value_or(false), "weighted: sub0 test2 ok");
    event.subtask_position = 1;
    event.test_ordinal = 1;
    event.verdict = Verdict::wrong_answer;
    event.score_fraction = 0.0;
    event.message = "weighted failure detail";
    expect(apply(event).value_or(false), "weighted: sub1 failing test");
    event = make_event_for(sub_id, run_id, JudgeEventKind::subtask_finished);
    event.subtask_position = 0;
    event.verdict = Verdict::ok;
    event.total_score = 50.0;
    event.max_score = 50.0;
    expect(apply(event).value_or(false), "weighted: sub0 finished");
    event.subtask_position = 1;
    event.verdict = Verdict::wrong_answer;
    event.total_score = 0.0;
    event.max_score = 50.0;
    event.short_circuited = true;
    expect(apply(event).value_or(false), "weighted: sub1 finished");
    event = make_event_for(sub_id, run_id, JudgeEventKind::run_finished);
    event.verdict = Verdict::ok;
    event.total_score = 999.0;
    event.max_score = 999.0;
    expect(apply(event).value_or(false), "weighted: run_finished applies policy score");
    const auto result = store.get_submission(learner1, sub_id);
    expect(result.has_value() && result->runs.size() == 1 &&
               result->runs[0].total_score == 100.0 && result->runs[0].max_score == 150.0 &&
               result->runs[0].verdict.has_value() &&
               *result->runs[0].verdict == "wrong_answer",
           "run_finished recomputes weighted total/max/verdict instead of trusting judge totals");
    const auto diagnostics = store.load_run_diagnostics(learner1, run_id);
    expect(diagnostics.has_value() && diagnostics->size() == 2 &&
               diagnostics->at(1).testcases.size() == 1 &&
               diagnostics->at(1).testcases[0].checker_message == "weighted failure detail",
           "exposed diagnostics keep the checker message for the owner");
  }

  policy_input.idempotency_key = "policy-expose";
  policy_input.scope_id = "sum-array";
  policy_input.expose_full_test_diagnostics = true;
  policy_input.subtask_weights_json = "{}";
  policy_input.fail_fast_subtask = false;
  const auto expose_policy = store.set_scoring_policy(service, policy_input);
  expect(expose_policy.has_value(), "sum-array policy with full diagnostics set");
  auto masked_input = input;
  masked_input.idempotency_key = "sub-expose-run";
  masked_input.task_ref = TaskVersionRef{.task_id = "sum-array", .task_version = 2};
  const auto expose_created = store.create_submission(learner1, masked_input);
  expect(expose_created.has_value(), "expose-policy submission created");
  if (expose_created.has_value()) {
    const auto& sub_id = expose_created->submission_id;
    const auto& run_id = expose_created->run_id;
    auto event = make_event_for(sub_id, run_id, JudgeEventKind::test_finished);
    event.subtask_position = 0;
    event.test_ordinal = 1;
    event.verdict = Verdict::wrong_answer;
    event.score_fraction = 0.0;
    event.message = "one";
    expect(apply(event).value_or(false), "expose: first failing test");
    event.test_ordinal = 2;
    event.message = "two";
    expect(apply(event).value_or(false), "expose: second failing test");
    auto before = store.load_run_diagnostics(learner1, run_id);
    expect(before.has_value() && before->size() == 1 && before->at(0).testcases.size() == 2 &&
               before->at(0).testcases[0].checker_message == "one" &&
               before->at(0).testcases[1].checker_message == "two",
           "exposed policy stores and returns both messages");
    auto hidden_policy = policy_input;
    hidden_policy.idempotency_key = "policy-hide";
    hidden_policy.expose_full_test_diagnostics = false;
    expect(store.set_scoring_policy(service, hidden_policy).has_value(),
           "policy switched to hidden diagnostics");
    const auto after = store.load_run_diagnostics(learner1, run_id);
    expect(after.has_value() && after->at(0).testcases.size() == 2 &&
               after->at(0).testcases[0].checker_message == "one" &&
               after->at(0).testcases[1].checker_message.empty(),
           "hidden diagnostics mask later messages on read");
  }

  policy_input.idempotency_key = "policy-hidden-default";
  policy_input.scope_id = "task-hidden";
  policy_input.expose_full_test_diagnostics = false;
  policy_input.fail_fast_subtask = false;
  policy_input.mode = ScoringMode::best_per_subtask;
  policy_input.subtask_weights_json = "{}";
  expect(store.set_scoring_policy(service, policy_input).has_value(), "hidden policy set");
  auto hidden_input = input;
  hidden_input.idempotency_key = "sub-hidden";
  hidden_input.task_ref = TaskVersionRef{.task_id = "task-hidden", .task_version = 1};
  hidden_input.grading.task_archive_ref = ObjectRef{};
  const auto hidden_created = store.create_submission(learner1, hidden_input);
  expect(hidden_created.has_value(), "hidden-policy submission created");
  if (hidden_created.has_value()) {
    const auto& sub_id = hidden_created->submission_id;
    const auto& run_id = hidden_created->run_id;
    auto event = make_event_for(sub_id, run_id, JudgeEventKind::test_finished);
    event.subtask_position = 0;
    event.test_ordinal = 1;
    event.verdict = Verdict::wrong_answer;
    event.score_fraction = 0.0;
    event.message = "secret one";
    expect(apply(event).value_or(false), "hidden: first failing test");
    event.test_ordinal = 2;
    event.message = "secret two";
    expect(apply(event).value_or(false), "hidden: second failing test");
    auto event_ready = make_event_for(sub_id, run_id, JudgeEventKind::subtask_finished);
    event_ready.subtask_position = 0;
    event_ready.verdict = Verdict::wrong_answer;
    event_ready.total_score = 0.0;
    event_ready.max_score = 100.0;
    event_ready.short_circuited = true;
    expect(apply(event_ready).value_or(false), "hidden: subtask finished");
    event_ready = make_event_for(sub_id, run_id, JudgeEventKind::run_finished);
    event_ready.verdict = Verdict::wrong_answer;
    event_ready.total_score = 0.0;
    event_ready.max_score = 100.0;
    expect(apply(event_ready).value_or(false), "hidden: run finished");
    auto after = store.load_run_diagnostics(learner1, run_id);
    expect(after.has_value() && after->size() == 1 && after->at(0).testcases.size() == 2 &&
               after->at(0).testcases[0].checker_message == "secret one" &&
               after->at(0).testcases[1].checker_message.empty(),
           "hidden diagnostics keep only the first failing message on read");
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(run_id)};
    auto stored = tx->exec_params(
        "SELECT checker_message FROM testcase_results"
        " WHERE run_id = $1::uuid AND subtask_position = 0 ORDER BY test_ordinal ASC",
        params);
    expect(stored.has_value() && stored->row_count() == 2 &&
               stored->text(0, 0) == "secret one" && stored->text(1, 0).empty(),
           "hidden diagnostics messages are masked before persisting");
  }

  policy_input.idempotency_key = "policy-binary";
  policy_input.scope_id = "task-binary";
  policy_input.mode = ScoringMode::binary;
  policy_input.fail_fast_subtask = false;
  policy_input.expose_full_test_diagnostics = false;
  policy_input.subtask_weights_json = "{}";
  expect(store.set_scoring_policy(service, policy_input).has_value(), "binary policy set");
  auto binary_input = input;
  binary_input.idempotency_key = "sub-binary";
  binary_input.task_ref = TaskVersionRef{.task_id = "task-binary", .task_version = 1};
  binary_input.grading.task_kind = TaskKind::batch;
  binary_input.grading.checker_kind = CheckerKind::testlib;
  binary_input.grading.task_archive_ref = ObjectRef{
      .bucket = "tasks", .key = "binary.tar", .sha256_hex = std::string(64, 'c'), .size_bytes = 2048};
  binary_input.grading.time_limit_ms = 1234;
  binary_input.grading.memory_used_limit_mb = 200;
  binary_input.grading.memory_reserved_limit_mb = 640;
  binary_input.grading.compile_time_limit_ms = 4321;
  binary_input.grading.compile_memory_limit_mb = 2048;
  binary_input.grading.output_limit_bytes = 12345;
  binary_input.grading.max_binary_bytes = 54321;
  const auto binary_created = store.create_submission(learner1, binary_input);
  expect(binary_created.has_value(), "binary-policy submission created");
  if (!binary_created.has_value()) {
    return;
  }
  const auto& binary_sub = binary_created->submission_id;
  const auto& binary_run1 = binary_created->run_id;
  auto binary_event = make_event_for(binary_sub, binary_run1, JudgeEventKind::compiling);
  expect(apply(binary_event).value_or(false), "binary: compiling");
  binary_event = make_event_for(binary_sub, binary_run1, JudgeEventKind::test_finished);
  binary_event.subtask_position = 0;
  binary_event.test_ordinal = 1;
  binary_event.verdict = Verdict::wrong_answer;
  binary_event.score_fraction = 0.0;
  binary_event.message = "binary failure";
  expect(apply(binary_event).value_or(false), "binary: failing test");
  binary_event = make_event_for(binary_sub, binary_run1, JudgeEventKind::subtask_finished);
  binary_event.subtask_position = 0;
  binary_event.verdict = Verdict::wrong_answer;
  binary_event.total_score = 0.0;
  binary_event.max_score = 100.0;
  binary_event.short_circuited = true;
  expect(apply(binary_event).value_or(false), "binary: subtask finished");
  binary_event = make_event_for(binary_sub, binary_run1, JudgeEventKind::run_finished);
  binary_event.verdict = Verdict::wrong_answer;
  binary_event.total_score = 0.0;
  binary_event.max_score = 100.0;
  expect(apply(binary_event).value_or(false), "binary: first run finished");
  auto after_binary = store.get_submission(learner1, binary_sub);
  expect(after_binary.has_value() && after_binary->runs[0].total_score == 0.0 &&
             after_binary->runs[0].verdict.has_value() &&
             *after_binary->runs[0].verdict == "wrong_answer",
         "binary mode zeroes a failing run");

  auto rejudge = TriggerRejudgeInput{};
  rejudge.idempotency_key = "rejudge-binary";
  rejudge.submission_id = binary_sub;
  rejudge.reason = "rejudge with policy";
  rejudge.request_id = "req-r";
  rejudge.traceparent = std::string{TRACEPARENT};
  const auto binary_run2 = store.trigger_rejudge(learner1, rejudge);
  expect(binary_run2.has_value() && binary_run2->run_number == 2,
         "rejudge run 2 appended");
  if (binary_run2.has_value()) {
    const auto replay_rejudge = store.trigger_rejudge(learner1, rejudge);
    expect(replay_rejudge.has_value() && replay_rejudge->run_id == binary_run2->run_id,
           "TriggerRejudge replay returns the original run");
    auto create_replay = store.create_submission(learner1, binary_input);
    expect(create_replay.has_value() && create_replay->run_id == binary_run1 &&
               create_replay->status == SubmissionStatus::finished,
           "CreateSubmission replay returns the original run and its status, not the active rejudge run");
    {
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(binary_run2->run_id)};
      auto outbox = tx->exec_params(
          "SELECT payload_bytes FROM outbox_events"
          " WHERE aggregate_id = $1 AND subject = 'cms.judge.jobs.submission'",
          params);
      expect(outbox.has_value() && outbox->row_count() == 1, "rejudge enqueues JudgeJob");
      if (outbox.has_value() && outbox->row_count() == 1) {
        auto bytes = outbox->bytea(0, 0);
        if (bytes.has_value()) {
          const auto job = decode_judge_job(*bytes);
          expect(job.has_value() && job->job_id == binary_run2->run_id &&
                     job->task_kind == TaskKind::batch &&
                     job->checker_kind == CheckerKind::testlib &&
                     job->task_archive_ref.key == "binary.tar" &&
                     job->task_archive_ref.size_bytes == 2048 &&
                     job->time_limit_ms == 1234 && job->memory_used_limit_mb == 200 &&
                     job->memory_reserved_limit_mb == 640 && job->compile_time_limit_ms == 4321 &&
                     job->compile_memory_limit_mb == 2048 && job->output_limit_bytes == 12345 &&
                     job->max_binary_bytes == 54321 && job->scoring_mode == ScoringMode::binary,
                 "rejudge reuses persisted grading inputs, limits, archive, and policy");
        }
      }
    }
    const auto& run2 = binary_run2->run_id;
    binary_event = make_event_for(binary_sub, run2, JudgeEventKind::compiling);
    expect(apply(binary_event).value_or(false), "binary run2 compiling");
    binary_event = make_event_for(binary_sub, run2, JudgeEventKind::test_finished);
    binary_event.subtask_position = 0;
    binary_event.test_ordinal = 1;
    binary_event.verdict = Verdict::ok;
    binary_event.score_fraction = 1.0;
    binary_event.message = "ok";
    expect(apply(binary_event).value_or(false), "binary run2 passing test");
    binary_event = make_event_for(binary_sub, run2, JudgeEventKind::subtask_finished);
    binary_event.subtask_position = 0;
    binary_event.verdict = Verdict::ok;
    binary_event.total_score = 100.0;
    binary_event.max_score = 100.0;
    expect(apply(binary_event).value_or(false), "binary run2 subtask finished");
    binary_event = make_event_for(binary_sub, run2, JudgeEventKind::run_finished);
    binary_event.verdict = Verdict::ok;
    binary_event.total_score = 100.0;
    binary_event.max_score = 100.0;
    expect(apply(binary_event).value_or(false), "binary run2 run finished");
    const auto after_binary2 = store.get_submission(learner1, binary_sub);
    expect(after_binary2.has_value() && after_binary2->runs.size() == 2 &&
               after_binary2->runs[1].total_score == 100.0 &&
               after_binary2->runs[1].verdict.has_value() &&
               *after_binary2->runs[1].verdict == "ok" &&
               after_binary2->runs[1].max_score == 100.0,
           "binary mode awards full score when every subtask passes");
  }

  policy_input.idempotency_key = "policy-single";
  policy_input.scope_id = "task-single";
  policy_input.mode = ScoringMode::best_single_submission;
  policy_input.fail_fast_subtask = true;
  policy_input.expose_full_test_diagnostics = false;
  policy_input.subtask_weights_json = "{}";
  expect(store.set_scoring_policy(service, policy_input).has_value(),
         "best-single policy set");
  auto single_input = input;
  single_input.idempotency_key = "sub-single";
  single_input.task_ref = TaskVersionRef{.task_id = "task-single", .task_version = 1};
  single_input.grading.task_archive_ref = ObjectRef{};
  const auto single_created = store.create_submission(learner1, single_input);
  expect(single_created.has_value(), "best-single submission created");
  if (single_created.has_value()) {
    const auto process_single_run = [&](const std::string& sub_id, const std::string& run_id,
                                        double fraction, Verdict expected_verdict,
                                        double expected_total, double expected_max) {
      auto event = make_event_for(sub_id, run_id, JudgeEventKind::compiling);
      expect(apply(event).value_or(false), "single: compiling");
      event = make_event_for(sub_id, run_id, JudgeEventKind::test_finished);
      event.subtask_position = 0;
      event.test_ordinal = 1;
      event.verdict = Verdict::ok;
      event.score_fraction = fraction;
      event.message = "ok";
      expect(apply(event).value_or(false), "single: test finished");
      event = make_event_for(sub_id, run_id, JudgeEventKind::subtask_finished);
      event.subtask_position = 0;
      event.verdict = fraction >= 1.0 ? Verdict::ok : Verdict::partially_correct;
      event.total_score = 100.0 * fraction;
      event.max_score = 100.0;
      expect(apply(event).value_or(false), "single: subtask finished");
      event = make_event_for(sub_id, run_id, JudgeEventKind::run_finished);
      event.verdict = fraction >= 1.0 ? Verdict::ok : Verdict::partially_correct;
      event.total_score = 100.0 * fraction;
      event.max_score = 100.0;
      expect(apply(event).value_or(false), "single: run finished");
      const auto finished_detail = store.get_submission(service, sub_id);
      if (!finished_detail.has_value()) {
        return;
      }
      auto found = false;
      for (const auto& run : finished_detail->runs) {
        if (run.id == run_id) {
          found = true;
          expect(run.total_score == expected_total && run.max_score == expected_max &&
                     run.verdict.has_value() &&
                     *run.verdict == verdict_token(expected_verdict),
                 "best-single effective score stored on the finished run");
        }
      }
      expect(found, "finished run present in history");
    };
    const auto& single_sub = single_created->submission_id;
    const auto& single_run1 = single_created->run_id;
    process_single_run(single_sub, single_run1, 0.4, Verdict::partially_correct, 40.0, 100.0);
    auto single_rejudge = rejudge;
    single_rejudge.idempotency_key = "rejudge-single-1";
    single_rejudge.submission_id = single_sub;
    auto single_run2 = store.trigger_rejudge(learner1, single_rejudge);
    expect(single_run2.has_value(), "best-single run2 triggered");
    if (single_run2.has_value()) {
      process_single_run(single_sub, single_run2->run_id, 1.0, Verdict::ok, 100.0, 100.0);
      auto single_rejudge2 = single_rejudge;
      single_rejudge2.idempotency_key = "rejudge-single-2";
      auto single_run3 = store.trigger_rejudge(learner1, single_rejudge2);
      expect(single_run3.has_value(), "best-single run3 triggered");
      if (single_run3.has_value()) {
        process_single_run(single_sub, single_run3->run_id, 0.25, Verdict::ok, 100.0, 100.0);
        const auto diagnostics = store.load_run_diagnostics(learner1, single_run3->run_id);
        expect(diagnostics.has_value() && diagnostics->size() == 1 &&
                   diagnostics->at(0).testcases.size() == 1 &&
                   diagnostics->at(0).testcases[0].score_fraction == 0.25,
               "best-single run3 keeps its own diagnostics while effective score is the best run");
      }
    }
  }

  auto super_input = input;
  super_input.idempotency_key = "sub-superseded";
  super_input.task_ref = TaskVersionRef{.task_id = "task-hidden", .task_version = 1};
  super_input.grading.task_archive_ref = ObjectRef{};
  const auto super_created = store.create_submission(learner1, super_input);
  expect(super_created.has_value(), "superseded-test submission created");
  if (super_created.has_value()) {
    auto super_rejudge = rejudge;
    super_rejudge.idempotency_key = "rejudge-superseded";
    super_rejudge.submission_id = super_created->submission_id;
    const auto super_run2 = store.trigger_rejudge(learner1, super_rejudge);
    expect(super_run2.has_value(), "superseded-test run2 active");
    const auto& sub_id = super_created->submission_id;
    const auto& old_run = super_created->run_id;
    auto event = make_event_for(sub_id, old_run, JudgeEventKind::compiling);
    expect(apply(event).value_or(false), "superseded run compiling");
    event = make_event_for(sub_id, old_run, JudgeEventKind::test_finished);
    event.subtask_position = 0;
    event.test_ordinal = 1;
    event.verdict = Verdict::ok;
    event.score_fraction = 1.0;
    event.message = "ok";
    expect(apply(event).value_or(false), "superseded run test");
    event = make_event_for(sub_id, old_run, JudgeEventKind::subtask_finished);
    event.subtask_position = 0;
    event.verdict = Verdict::ok;
    event.total_score = 100.0;
    event.max_score = 100.0;
    expect(apply(event).value_or(false), "superseded run subtask");
    event = make_event_for(sub_id, old_run, JudgeEventKind::run_finished);
    event.verdict = Verdict::ok;
    event.total_score = 100.0;
    event.max_score = 100.0;
    expect(apply(event).value_or(false), "superseded run finished");
    {
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(sub_id)};
      auto graded = tx->exec_params(
          "SELECT count(*)::text FROM outbox_events"
          " WHERE aggregate_type = 'submission' AND aggregate_id = $1",
          params);
      expect(graded.has_value() && graded->text(0, 0) == "0",
             "superseded run does not emit a graded domain event");
    }
    if (super_run2.has_value()) {
      event = make_event_for(sub_id, super_run2->run_id, JudgeEventKind::test_finished);
      event.subtask_position = 0;
      event.test_ordinal = 1;
      event.verdict = Verdict::ok;
      event.score_fraction = 1.0;
      event.message = "ok";
      expect(apply(event).value_or(false), "active run test");
      event = make_event_for(sub_id, super_run2->run_id, JudgeEventKind::subtask_finished);
      event.subtask_position = 0;
      event.verdict = Verdict::ok;
      event.total_score = 100.0;
      event.max_score = 100.0;
      expect(apply(event).value_or(false), "active run subtask");
      event = make_event_for(sub_id, super_run2->run_id, JudgeEventKind::run_finished);
      event.verdict = Verdict::ok;
      event.total_score = 100.0;
      event.max_score = 100.0;
      expect(apply(event).value_or(false), "active run finished");
      auto conn = (*pool)->acquire();
      auto tx = cms::db::PgTransaction::begin(*conn);
      const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(sub_id)};
      auto graded = tx->exec_params(
          "SELECT count(*)::text FROM outbox_events"
          " WHERE aggregate_type = 'submission' AND aggregate_id = $1"
          "   AND subject = 'cms.domain.submission.graded'",
          params);
      expect(graded.has_value() && graded->text(0, 0) == "1",
             "active run emits exactly one graded domain event");
    }
  }

  for (const auto* key : {"page-1", "page-2", "page-3"}) {
    auto page_input = input;
    page_input.idempotency_key = key;
    page_input.task_ref = TaskVersionRef{.task_id = "page-task", .task_version = 1};
    page_input.grading.task_archive_ref = ObjectRef{};
    expect(store.create_submission(learner1, page_input).has_value(),
           "pagination submission created");
  }
  auto first_filter = ListSubmissionsFilter{};
  first_filter.page_size = 1;
  const auto page1 = store.list_submissions(learner1, first_filter);
  expect(page1.has_value() && page1->submissions.size() == 1 && page1->has_more &&
             !page1->next_page_token.empty(),
         "keyset page 1 has one row and a next token");
  auto seen_ids = std::vector<std::string>{};
  std::string page_token;
  if (page1.has_value()) {
    page_token = page1->next_page_token;
    seen_ids.push_back(page1->submissions[0].submission.id);
  }
  auto pages = 0;
  while (!page_token.empty() && pages < 20) {
    auto filter = first_filter;
    filter.page_token = page_token;
    const auto page = store.list_submissions(learner1, filter);
    expect(page.has_value(), "keyset next page succeeds");
    if (!page.has_value()) {
      break;
    }
    ++pages;
    for (const auto& item : page->submissions) {
      seen_ids.push_back(item.submission.id);
    }
    page_token = page->next_page_token;
  }
  auto unique_ids = seen_ids;
  std::sort(unique_ids.begin(), unique_ids.end());
  unique_ids.erase(std::unique(unique_ids.begin(), unique_ids.end()), unique_ids.end());
  expect(unique_ids.size() == seen_ids.size() && seen_ids.size() >= 3,
         "keyset pagination walks every submission once without overlap");
  auto bad_token_filter = first_filter;
  bad_token_filter.page_token = "garbage";
  expect(!store.list_submissions(learner1, bad_token_filter).has_value(),
         "malformed page token rejected");

  auto other_input = input;
  other_input.idempotency_key = "sub-other";
  other_input.principal_id = learner2_id;
  other_input.task_ref = TaskVersionRef{.task_id = "other-task", .task_version = 1};
  other_input.grading.task_archive_ref = ObjectRef{};
  const auto other_created = store.create_submission(learner2, other_input);
  expect(other_created.has_value(), "second principal submission created");
  const auto erase_denied_learner = store.erase_principal(learner1, learner1_id);
  expect(!erase_denied_learner.has_value() &&
             erase_denied_learner.error().code == cms::ErrorCode::permission_denied,
         "learner cannot erase a principal");
  const auto erase_denied_service = store.erase_principal(service_no_read, learner1_id);
  expect(!erase_denied_service.has_value() &&
             erase_denied_service.error().code == cms::ErrorCode::permission_denied,
         "service without user:write cannot erase a principal");
  auto source_refs = std::vector<ObjectRef>{};
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(learner1_id)};
    auto rows = tx->exec_params(
        "SELECT source_bucket, source_key, source_sha256, source_size_bytes::text"
        " FROM submissions WHERE principal_id = $1::uuid ORDER BY id ASC",
        params);
    expect(rows.has_value(), "source references read before erase");
    if (rows.has_value()) {
      for (int row = 0; row < rows->row_count(); ++row) {
        auto size = std::stoll(std::string{rows->text(row, 3)});
        source_refs.push_back(ObjectRef{.bucket = std::string{rows->text(row, 0)},
                                        .key = std::string{rows->text(row, 1)},
                                        .sha256_hex = std::string{rows->text(row, 2)},
                                        .size_bytes = size});
      }
    }
  }
  const auto erased = store.erase_principal(admin_eraser, learner1_id, "req-erase", TRACEPARENT);
  expect(erased.has_value() && *erased == static_cast<std::int64_t>(source_refs.size()) &&
             *erased > 0,
         "admin with user:write erases every submission of the principal");
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(learner1_id)};
    auto remaining = tx->exec_params(
        "SELECT (SELECT count(*) FROM submissions WHERE principal_id = $1::uuid)::text,"
        " (SELECT count(*) FROM submission_runs r JOIN submissions s ON s.id = r.submission_id"
        "   WHERE s.principal_id = $1::uuid)::text",
        params);
    expect(remaining.has_value() && remaining->text(0, 0) == "0" &&
               remaining->text(0, 1) == "0",
           "erasure cascades submissions and runs");
    auto deletes = tx->exec_params(
        "SELECT payload_bytes FROM outbox_events"
        " WHERE subject = 'cms.domain.submission.source_delete' ORDER BY id ASC",
        std::span<const cms::db::PgParam>{});
    expect(deletes.has_value() &&
               deletes->row_count() == static_cast<int>(source_refs.size()),
           "erasure enqueues one source-delete outbox event per deleted submission");
    auto found_refs = std::vector<ObjectRef>{};
    if (deletes.has_value()) {
      for (int row = 0; row < deletes->row_count(); ++row) {
        auto bytes = deletes->bytea(row, 0);
        if (bytes.has_value()) {
          auto ref = decode_source_delete_ref(*bytes);
          if (ref.has_value()) {
            found_refs.push_back(*ref);
          }
        }
      }
    }
    auto matches = found_refs.size() == source_refs.size();
    for (const auto& expected : source_refs) {
      const auto present = std::any_of(found_refs.begin(), found_refs.end(),
                                       [&expected](const ObjectRef& found) {
                                         return found.bucket == expected.bucket &&
                                                found.key == expected.key &&
                                                found.sha256_hex == expected.sha256_hex &&
                                                found.size_bytes == expected.size_bytes;
                                       });
      matches = matches && present;
    }
    expect(matches, "source-delete payloads decode to each unreferenced source ObjectRef");
  }
  if (other_created.has_value()) {
    const auto survivor = store.get_submission(service, other_created->submission_id);
    expect(survivor.has_value() && survivor->runs.size() == 1,
           "erasure of one principal leaves another principal's submission intact");
  }

  auto live_publisher = FakeBusPublisher{};
  auto relayed = relay_outbox_once(**pool, live_publisher, OutboxRelayConfig{.batch_size = 1000});
  expect(relayed.has_value() && relayed->claimed > 0 &&
             relayed->published == relayed->claimed && relayed->failed == 0,
         "outbox relay publishes every pending row with wire headers");
  bool saw_judge_job = false;
  bool saw_source_delete = false;
  bool headers_complete = true;
  for (const auto& item : live_publisher.published) {
    saw_judge_job = saw_judge_job || item.subject == "cms.judge.jobs.submission";
    saw_source_delete = saw_source_delete || item.subject == "cms.domain.submission.source_delete";
    bool has_id = false;
    bool has_trace = false;
    bool has_request = false;
    bool has_proto = false;
    for (const auto& [name, value] : item.headers) {
      (void)value;
      has_id = has_id || name == "Nats-Msg-Id";
      has_trace = has_trace || name == "traceparent";
      has_request = has_request || name == "x-request-id";
      has_proto = has_proto || name == "x-cms-proto-type";
    }
    headers_complete = headers_complete && has_id && has_trace && has_request && has_proto;
  }
  expect(saw_judge_job && saw_source_delete && headers_complete,
         "relay publishes JudgeJob and source-delete rows with mandatory headers");
  const auto second_relay = relay_outbox_once(**pool, live_publisher,
                                              OutboxRelayConfig{.batch_size = 1000});
  expect(second_relay.has_value() && second_relay->claimed == 0,
         "already-published outbox rows are not republished");

  auto relay_input = other_input;
  relay_input.idempotency_key = "sub-relay-failure";
  relay_input.source_bytes = "int main() { return 9; }\n";
  const auto relay_sub = store.create_submission(learner2, relay_input);
  expect(relay_sub.has_value(), "relay failure submission created");
  if (relay_sub.has_value()) {
    const auto bad_lease =
        relay_outbox_once(**pool, live_publisher,
                          OutboxRelayConfig{.batch_size = 8, .claim_lease_seconds = 0});
    expect(!bad_lease.has_value() && bad_lease.error().code == cms::ErrorCode::invalid_argument,
           "outbox relay rejects a non-positive claim lease");
    auto row_unlocked_during_publish = std::atomic<bool>{false};
    live_publisher.on_publish = [&] {
      auto conn = (*pool)->acquire();
      if (!conn.has_value()) {
        return;
      }
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (!tx.has_value()) {
        return;
      }
      const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(relay_sub->run_id)};
      auto row = tx->exec_params(
          "SELECT id::text FROM outbox_events"
          " WHERE aggregate_id = $1 AND subject = 'cms.judge.jobs.submission'"
          "   AND published_at IS NULL"
          " ORDER BY created_at DESC LIMIT 1 FOR UPDATE NOWAIT",
          params);
      row_unlocked_during_publish.store(row.has_value());
      static_cast<void>(tx->rollback());
    };
    const auto unlocked_relay =
        relay_outbox_once(**pool, live_publisher, OutboxRelayConfig{.batch_size = 1000});
    live_publisher.on_publish = {};
    expect(unlocked_relay.has_value() && unlocked_relay->claimed == 1 &&
               unlocked_relay->published == 1 && unlocked_relay->failed == 0,
           "outbox relay publishes the leased row");
    expect(row_unlocked_during_publish.load(),
           "outbox relay holds no database transaction while publishing to NATS");

    auto relay_failure_input = relay_input;
    relay_failure_input.idempotency_key = "sub-relay-failure-2";
    relay_failure_input.source_bytes = "int main() { return 11; }\n";
    const auto relay_fail_sub = store.create_submission(learner2, relay_failure_input);
    expect(relay_fail_sub.has_value(), "relay failure submission created again");
    if (relay_fail_sub.has_value()) {
      live_publisher.fail_next = true;
      const auto failed_relay =
          relay_outbox_once(**pool, live_publisher, OutboxRelayConfig{.batch_size = 1000});
      expect(failed_relay.has_value() && failed_relay->claimed == 1 &&
                 failed_relay->published == 0 && failed_relay->failed == 1,
             "failed publish is recorded as a retryable failure");
      {
        auto conn = (*pool)->acquire();
        auto tx = cms::db::PgTransaction::begin(*conn);
        const std::array<cms::db::PgParam, 1> params{
            cms::db::PgParam::text(relay_fail_sub->run_id)};
        auto row = tx->exec_params(
            "SELECT attempts::text, published_at IS NULL FROM outbox_events"
            " WHERE aggregate_id = $1 AND subject = 'cms.judge.jobs.submission'",
            params);
        expect(row.has_value() && row->text(0, 0) == "1" && row->text(0, 1) == "t",
               "failed row records one attempt and stays unpublished");
        auto due = tx->exec_params(
            "UPDATE outbox_events SET next_attempt_at = now()"
            " WHERE aggregate_id = $1 AND subject = 'cms.judge.jobs.submission'",
            params);
        expect(due.has_value(), "failed row made due for retry");
        expect(tx->commit().has_value(), "retry setup committed");
      }
      const auto retried =
          relay_outbox_once(**pool, live_publisher, OutboxRelayConfig{.batch_size = 1000});
      expect(retried.has_value() && retried->published == 1 && retried->failed == 0,
             "failed row publishes on retry");
    }
  }

  // Teacher actor: human capability and ownership checks, never the machine service bypass.
  {
    const std::string teacher_id = "01950000-0000-7000-8000-0000000000b1";
    const auto teacher = make_teacher(teacher_id);
    const auto teacher_grader = make_teacher(teacher_id, true, true, true);
    auto teacher_input = input;
    teacher_input.idempotency_key = "sub-teacher-own";
    teacher_input.principal_id = teacher_id;
    teacher_input.source_bytes = "int main() { return 12; }\n";
    const auto teacher_created = store.create_submission(teacher, teacher_input);
    expect(teacher_created.has_value(),
           "teacher with submission:read creates their own submission");
    auto foreign_target_input = input;
    foreign_target_input.idempotency_key = "sub-teacher-target";
    foreign_target_input.principal_id = learner2_id;
    foreign_target_input.source_bytes = "int main() { return 13; }\n";
    const auto foreign_target = store.create_submission(learner2, foreign_target_input);
    expect(foreign_target.has_value(),
           "learner target submission for teacher ownership checks created");
    if (teacher_created.has_value() && foreign_target.has_value()) {
      expect(store.get_submission(teacher, teacher_created->submission_id).has_value(),
             "teacher reads their own submission");
      const auto teacher_list = store.list_submissions(teacher, make_filter(50));
      expect(teacher_list.has_value() && teacher_list->submissions.size() == 1 &&
                 teacher_list->submissions[0].submission.id == teacher_created->submission_id,
             "teacher list is scoped to their own submissions");
      expect(store.load_run_diagnostics(teacher, teacher_created->run_id).has_value(),
             "teacher reads their own run diagnostics");
      auto teacher_rejudge = TriggerRejudgeInput{};
      teacher_rejudge.idempotency_key = "teacher-rejudge-own";
      teacher_rejudge.submission_id = teacher_created->submission_id;
      teacher_rejudge.reason = "teacher own rejudge";
      teacher_rejudge.request_id = "req-teacher";
      teacher_rejudge.traceparent = std::string{TRACEPARENT};
      expect(store.trigger_rejudge(teacher_grader, teacher_rejudge).has_value(),
             "teacher with submission:grade rejudges their own submission");

      auto foreign_rejudge = teacher_rejudge;
      foreign_rejudge.idempotency_key = "teacher-rejudge-foreign";
      foreign_rejudge.submission_id = foreign_target->submission_id;
      const auto foreign_rejudge_result = store.trigger_rejudge(teacher_grader, foreign_rejudge);
      expect(!foreign_rejudge_result.has_value() &&
                 foreign_rejudge_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot rejudge another principal's submission");

      auto foreign_list = make_filter(10);
      foreign_list.principal_id = learner1_id;
      const auto foreign_list_result = store.list_submissions(teacher, foreign_list);
      expect(!foreign_list_result.has_value() &&
                 foreign_list_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot list another principal's submissions");

      auto foreign_create = teacher_input;
      foreign_create.idempotency_key = "sub-teacher-foreign";
      foreign_create.principal_id = learner1_id;
      const auto foreign_create_result = store.create_submission(teacher, foreign_create);
      expect(!foreign_create_result.has_value() &&
                 foreign_create_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot create a submission for another principal");

      const auto foreign_diag = store.load_run_diagnostics(teacher, foreign_target->run_id);
      expect(!foreign_diag.has_value() &&
                 foreign_diag.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot read another principal's run diagnostics");

      auto teacher_policy = SetScoringPolicyInput{};
      teacher_policy.idempotency_key = "policy-teacher";
      teacher_policy.scope_kind = "task";
      teacher_policy.scope_id = "teacher-task";
      teacher_policy.mode = ScoringMode::binary;
      teacher_policy.request_id = "req-teacher-policy";
      teacher_policy.traceparent = std::string{TRACEPARENT};
      const auto teacher_policy_result = store.set_scoring_policy(teacher_grader, teacher_policy);
      expect(!teacher_policy_result.has_value() &&
                 teacher_policy_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot set a scoring policy");

      const auto teacher_event = make_event_for(teacher_created->submission_id,
                                                teacher_created->run_id,
                                                JudgeEventKind::compiling);
      const auto teacher_apply_result =
          store.apply_judge_event(teacher_grader, teacher_event, "req-teacher-event", TRACEPARENT);
      expect(!teacher_apply_result.has_value() &&
                 teacher_apply_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot apply judge events");

      const auto teacher_erase_result = store.erase_principal(teacher_grader, learner2_id);
      expect(!teacher_erase_result.has_value() &&
                 teacher_erase_result.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot erase a principal");

      const auto teacher_without_read = make_teacher(teacher_id, true, false, true);
      const auto denied_own_read =
          store.get_submission(teacher_without_read, teacher_created->submission_id);
      expect(!denied_own_read.has_value() &&
                 denied_own_read.error().code == cms::ErrorCode::permission_denied,
             "teacher without submission:read is denied even on their own submission");
    }
    if (foreign_target.has_value()) {
      const auto foreign_read = store.get_submission(teacher, foreign_target->submission_id);
      expect(!foreign_read.has_value() &&
                 foreign_read.error().code == cms::ErrorCode::permission_denied,
             "teacher cannot read another principal's submission");
    }
  }

  // Per-run advisory lock serializes judge event application across replicas.
  {
    auto concurrent_input = input;
    concurrent_input.idempotency_key = "sub-concurrency";
    concurrent_input.source_bytes = "int main() { return 5; }\n";
    const auto concurrent_created = store.create_submission(learner1, concurrent_input);
    expect(concurrent_created.has_value(), "concurrency submission created");
    if (concurrent_created.has_value()) {
      const auto& sub_id = concurrent_created->submission_id;
      const auto& run_id = concurrent_created->run_id;
      constexpr std::size_t TEST_WORKERS = 4;
      auto test_events = std::array<cms::judge::wire::JudgeEvent, TEST_WORKERS>{};
      for (std::size_t index = 0; index < TEST_WORKERS; ++index) {
        auto event = make_event_for(sub_id, run_id, JudgeEventKind::test_finished);
        event.subtask_position = 0;
        event.test_ordinal = static_cast<std::int32_t>(index) + 1;
        event.verdict = Verdict::ok;
        event.score_fraction = 1.0;
        event.event_seq = static_cast<std::int64_t>(index) + 1;
        test_events[index] = event;
      }
      auto outcomes = std::array<std::optional<bool>, TEST_WORKERS>{};
      auto barrier = std::atomic<int>{0};
      auto workers = std::vector<std::thread>{};
      for (std::size_t index = 0; index < TEST_WORKERS; ++index) {
        workers.emplace_back([&, index] {
          while (barrier.load() < static_cast<int>(TEST_WORKERS)) {
            std::this_thread::yield();
          }
          auto applied =
              store.apply_judge_event(service, test_events[index], "req-race", TRACEPARENT);
          if (applied.has_value()) {
            outcomes[index] = *applied;
          }
        });
      }
      barrier.store(static_cast<int>(TEST_WORKERS));
      for (auto& worker : workers) {
        worker.join();
      }
      const auto all_applied = std::all_of(outcomes.begin(), outcomes.end(),
                                           [](const std::optional<bool>& outcome) {
                                             return outcome.has_value() && *outcome;
                                           });
      expect(all_applied, "concurrent test_finished events apply without loss or error");
      {
        auto conn = (*pool)->acquire();
        const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(run_id)};
        auto rows = conn->exec_params(
            "SELECT count(*)::text FROM testcase_results WHERE run_id = $1::uuid", params);
        expect(rows.has_value() && rows->text(0, 0) == "4",
               "concurrent test_finished events retain every testcase row");
      }
      auto finished = make_event_for(sub_id, run_id, JudgeEventKind::run_finished);
      finished.verdict = Verdict::ok;
      finished.total_score = 100.0;
      finished.max_score = 100.0;
      finished.event_seq = 99;
      auto finished_outcomes = std::array<std::optional<bool>, 2>{};
      barrier.store(0);
      workers.clear();
      for (std::size_t index = 0; index < finished_outcomes.size(); ++index) {
        workers.emplace_back([&, index] {
          while (barrier.load() < 2) {
            std::this_thread::yield();
          }
          auto applied = store.apply_judge_event(service, finished, "req-race", TRACEPARENT);
          if (applied.has_value()) {
            finished_outcomes[index] = *applied;
          }
        });
      }
      barrier.store(2);
      for (auto& worker : workers) {
        worker.join();
      }
      expect(finished_outcomes[0].has_value() && finished_outcomes[1].has_value(),
             "concurrent run_finished events both complete without error");
      if (finished_outcomes[0].has_value() && finished_outcomes[1].has_value()) {
        expect(static_cast<int>(*finished_outcomes[0]) +
                       static_cast<int>(*finished_outcomes[1]) == 1,
               "per-run lock makes exactly one racing run_finished event change state");
      }
      {
        auto conn = (*pool)->acquire();
        const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(sub_id)};
        auto graded = conn->exec_params(
            "SELECT count(*)::text FROM outbox_events"
            " WHERE aggregate_id = $1 AND subject = 'cms.domain.submission.graded'",
            params);
        expect(graded.has_value() && graded->text(0, 0) == "1",
               "racing run_finished events enqueue exactly one graded event");
      }
    }
  }
}

}  // namespace

auto main() -> int {
  try {
    if (sodium_init() < 0) {
      std::cerr << "libsodium failed to initialize\n";
      return 1;
    }
    test_source_cap_and_tokens();
    test_weights_json();
    test_scoring_modes();
    test_best_single_and_mode_aggregation();
    test_event_stream();
    const char* dsn = std::getenv("CMS_WAVE4_SUBMISSION_DSN");
    if (dsn != nullptr) {
      test_live_postgres(dsn);
    } else {
      std::cout << "CMS_WAVE4_SUBMISSION_DSN not set; skipped live PG tests\n";
    }
  } catch (const std::exception& error) {
    std::cerr << "uncaught exception: " << error.what() << '\n';
    return 1;
  }
  if (g_failures != 0) {
    std::cerr << g_failures << " submission test(s) failed\n";
    return 1;
  }
  std::cout << "cms_submission_tests: all checks passed\n";
  return 0;
}
