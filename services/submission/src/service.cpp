#include <cms/submission/service.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/judge/archive.hpp>
#include <cms/rpc/status.hpp>
#include <cms/submission/proto_mapping.hpp>

namespace cms::submission {
namespace {

auto stream_topic_for(std::string_view job_id) -> std::string {
  return "cms.judge.events.submission." + std::string{job_id};
}

auto denial_error_code(std::string_view denial_code) -> cms::ErrorCode {
  if (denial_code == "late_disallowed" || denial_code == "not_open" ||
      denial_code == "timer_not_started") {
    return cms::ErrorCode::conflict;
  }
  if (denial_code == "assignment_mismatch") {
    return cms::ErrorCode::invalid_argument;
  }
  return cms::ErrorCode::permission_denied;
}

auto fill_testcase(const TestCaseResult& tc, cms::v1::TestcaseResult* out) -> void {
  out->set_subtask_position(tc.subtask_position);
  out->set_test_ordinal(tc.test_ordinal);
  out->set_verdict(to_proto_verdict(tc.verdict));
  out->set_time_ms(tc.time_ms);
  out->set_memory_kb(tc.memory_kb);
  out->set_score_fraction(tc.score_fraction);
  out->set_checker_message(tc.checker_message);
}

auto fill_subtask(const SubtaskScore& subtask, cms::v1::SubtaskResult* out) -> void {
  out->set_subtask_position(subtask.subtask_position);
  out->set_earned_points(subtask.earned_points);
  out->set_max_points(subtask.max_points);
  out->set_aggregate_verdict(to_proto_verdict(subtask.aggregate_verdict));
  out->set_short_circuited(subtask.short_circuited);
  for (const auto& tc : subtask.testcases) {
    fill_testcase(tc, out->add_testcases());
  }
}

auto fill_event(const cms::judge::wire::JudgeEvent& event, cms::v1::JudgeEvent* out) -> void {
  out->set_job_id(event.job_id);
  out->set_job_kind(static_cast<cms::v1::JudgeJobKind>(static_cast<int>(event.job_kind)));
  out->set_submission_id(event.submission_id);
  out->set_run_id(event.run_id);
  out->set_event_seq(event.event_seq);
  out->set_event_kind(static_cast<cms::v1::JudgeEventKind>(static_cast<int>(event.event_kind)));
  out->set_subtask_position(event.subtask_position);
  out->set_test_ordinal(event.test_ordinal);
  out->set_verdict(to_proto_verdict(event.verdict));
  out->set_time_ms(event.time_ms);
  out->set_memory_kb(event.memory_kb);
  out->set_score_fraction(event.score_fraction);
  out->set_total_score(event.total_score);
  out->set_max_score(event.max_score);
  out->set_short_circuited(event.short_circuited);
  out->set_message(event.message);
  out->set_compiler_output(event.compiler_output);
  out->set_sandbox_profile_version(event.sandbox_profile_version);
  out->set_cgroup_events_summary(event.cgroup_events_summary);
  out->set_request_id(event.request_id);
  out->set_traceparent(event.traceparent);
  set_timestamp_ms(out->mutable_occurred_at(), event.occurred_at_epoch_ms);
}

}  // namespace

auto resolve_task_archive_ref(cms::judge::wire::ObjectRef& ref, SourceObjectReader& reader)
    -> Result<void> {
  if (ref.key.empty() || ref.size_bytes > 0) {
    return {};
  }
  if (ref.size_bytes < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_archive_ref size_bytes is negative"));
  }
  if (ref.bucket.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_archive_ref has no bucket"));
  }
  const auto sha_ok = ref.sha256_hex.size() == 64 &&
                      std::all_of(ref.sha256_hex.begin(), ref.sha256_hex.end(), [](char ch) {
                        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
                      });
  if (!sha_ok) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "task_archive_ref sha256_hex must be 64 lowercase hex"));
  }
  const auto bound = static_cast<std::size_t>(cms::judge::nsjail::MAX_ARCHIVE_BUNDLE_BYTES);
  // The bank normally supplies archive_size_bytes; a zero size falls back to the object store's
  // HEAD Content-Length so the archive is never buffered in memory. The judge verifies the
  // archive digest against the bank-recorded sha256 when it downloads the bundle.
  auto size = reader.object_size(ref.bucket, ref.key, bound);
  if (!size.has_value()) {
    return std::unexpected(size.error());
  }
  if (*size <= 0 || static_cast<std::uint64_t>(*size) > static_cast<std::uint64_t>(bound)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "task archive object is empty or exceeds the bundle bound"));
  }
  ref.size_bytes = *size;
  return {};
}

SubmissionServiceImpl::SubmissionServiceImpl(SubmissionStore& store, SourceObjectReader& reader,
                                             BankGradingSource& bank,
                                             ClassroomEligibilitySource& classroom,
                                             JudgeEventStreamHub& hub)
    : store_(&store), reader_(&reader), bank_(&bank), classroom_(&classroom), hub_(&hub) {}

auto SubmissionServiceImpl::resolve_actor(const cms::rpc::VerifiedCall& call)
    -> Result<cms::authz::ActorContext> {
  if (call.claims.sub.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion subject is empty"));
  }
  auto kind = cms::authz::parse_actor_kind(call.claims.actor_kind);
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  auto caps = cms::authz::parse_capability_mask(call.claims.caps);
  if (!caps.has_value()) {
    return std::unexpected(caps.error());
  }
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = call.claims.sub;
  actor.kind = *kind;
  actor.effective_caps = *caps;
  actor.service_name = call.caller_service;
  return actor;
}

auto SubmissionServiceImpl::fill_run(const cms::authz::ActorContext& actor,
                                     const SubmissionRunRecord& run, cms::v1::SubmissionRun* out)
    -> Result<void> {
  out->set_run_id(run.id);
  out->set_run_number(run.run_number);
  out->set_reason(run.reason);
  auto status = parse_submission_status(run.status);
  if (!status.has_value()) {
    return std::unexpected(status.error());
  }
  out->set_status(to_proto_submission_status(*status));
  if (run.verdict.has_value() && !run.verdict->empty()) {
    auto verdict = cms::judge::wire::parse_verdict_token(*run.verdict);
    if (!verdict.has_value()) {
      return std::unexpected(verdict.error());
    }
    out->set_verdict(to_proto_verdict(*verdict));
  }
  out->set_total_score(run.total_score);
  out->set_max_score(run.max_score);
  out->set_max_time_ms(run.max_time_ms);
  out->set_max_memory_kb(run.max_memory_kb);
  out->set_compiler_output(run.compiler_output);
  if (auto created = parse_pg_timestamp(run.created_at, out->mutable_created_at());
      !created.has_value()) {
    return std::unexpected(created.error());
  }
  if (run.finished_at.has_value() &&
      !run.finished_at->empty()) {
    if (auto finished = parse_pg_timestamp(*run.finished_at, out->mutable_finished_at());
        !finished.has_value()) {
      return std::unexpected(finished.error());
    }
  }
  out->set_job_id(run.id);
  out->set_stream_topic(stream_topic_for(run.id));
  auto diagnostics = store_->load_run_diagnostics(actor, run.id);
  if (!diagnostics.has_value()) {
    return std::unexpected(diagnostics.error());
  }
  for (const auto& subtask : *diagnostics) {
    fill_subtask(subtask, out->add_subtasks());
  }
  return {};
}

auto SubmissionServiceImpl::fill_detail(const cms::authz::ActorContext& actor,
                                       const SubmissionDetail& detail,
                                       cms::v1::SubmissionDetail* out) -> Result<void> {
  const auto& submission = detail.submission;
  out->set_submission_id(submission.id);
  out->set_principal_id(submission.principal_id);
  out->mutable_task_ref()->set_task_id(submission.task_id);
  out->mutable_task_ref()->set_task_version(submission.task_version);
  out->set_classroom_id(submission.classroom_id);
  out->set_assignment_id(submission.assignment_id);
  auto language = cms::judge::wire::parse_language_token(submission.language);
  if (!language.has_value()) {
    return std::unexpected(language.error());
  }
  out->set_language(to_proto_language(*language));
  out->mutable_source_ref()->set_bucket(submission.source_bucket);
  out->mutable_source_ref()->set_key(submission.source_key);
  out->mutable_source_ref()->set_sha256_hex(submission.source_sha256);
  out->mutable_source_ref()->set_size_bytes(submission.source_size_bytes);
  out->set_in_olympiad_window(submission.in_olympiad_window);
  if (auto submitted = parse_pg_timestamp(submission.submitted_at, out->mutable_submitted_at());
      !submitted.has_value()) {
    return std::unexpected(submitted.error());
  }
  if (submission.active_run_id.has_value()) {
    const auto active_id = *submission.active_run_id;
    out->set_job_id(active_id);
    out->set_stream_topic(stream_topic_for(active_id));
  }
  for (const auto& run : detail.runs) {
    auto* proto_run = out->add_run_history();
    if (auto filled = fill_run(actor, run, proto_run); !filled.has_value()) {
      return std::unexpected(filled.error());
    }
    if (submission.active_run_id.has_value() && run.id == *submission.active_run_id) {
      *out->mutable_active_run() = *proto_run;
    }
  }
  return {};
}

grpc::Status SubmissionServiceImpl::CreateSubmission(grpc::ServerContext*,
                                                     const cms::v1::CreateSubmissionRequest* request,
                                                     cms::v1::CreateSubmissionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  const auto task_ref = cms::judge::wire::TaskVersionRef{
      .task_id = request->task_ref().task_id(),
      .task_version = request->task_ref().task_version(),
  };
  auto grading = bank_->fetch_grading(task_ref, call->request_id, call->traceparent);
  if (!grading.has_value()) {
    return cms::rpc::to_grpc_status(grading.error());
  }
  auto language = to_wire_language(request->language());
  if (!language.has_value()) {
    return cms::rpc::to_grpc_status(language.error());
  }
  if (!grading->allowed_languages.empty() &&
      std::find(grading->allowed_languages.begin(), grading->allowed_languages.end(), *language) ==
          grading->allowed_languages.end()) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "language is not allowed for this task"));
  }
  auto in_olympiad_window = false;
  if (!request->classroom_id().empty() && !request->assignment_id().empty()) {
    auto eligibility = classroom_->check_eligibility(
        request->classroom_id(), request->assignment_id(), actor->principal_id, call->request_id,
        call->traceparent);
    if (!eligibility.has_value()) {
      return cms::rpc::to_grpc_status(eligibility.error());
    }
    if (!eligibility->allowed) {
      const auto code = denial_error_code(eligibility->denial_code);
      const auto detail = eligibility->denial_code.empty() ? std::string{"not_allowed"}
                                                           : eligibility->denial_code;
      return cms::rpc::to_grpc_status(
          Error::make(code, "submission rejected by classroom policy: " + detail));
    }
    in_olympiad_window = eligibility->in_olympiad_window;
  }
  if (auto resolved = resolve_task_archive_ref(grading->grading.task_archive_ref, *reader_);
      !resolved.has_value()) {
    return cms::rpc::to_grpc_status(resolved.error());
  }
  auto input = CreateSubmissionInput{};
  input.idempotency_key = request->idempotency_key();
  input.principal_id = actor->principal_id;
  input.task_ref = task_ref;
  input.classroom_id = request->classroom_id();
  input.assignment_id = request->assignment_id();
  input.language = *language;
  input.source_bytes = request->source_bytes();
  input.in_olympiad_window = in_olympiad_window;
  input.grading = grading->grading;
  input.request_id = call->request_id;
  input.traceparent = call->traceparent;
  auto created = store_->create_submission(*actor, input);
  if (!created.has_value()) {
    return cms::rpc::to_grpc_status(created.error());
  }
  response->set_submission_id(created->submission_id);
  response->set_run_id(created->run_id);
  response->set_status(to_proto_submission_status(created->status));
  response->set_in_olympiad_window(created->in_olympiad_window);
  if (auto submitted = parse_pg_timestamp(created->submitted_at, response->mutable_submitted_at());
      !submitted.has_value()) {
    return cms::rpc::to_grpc_status(submitted.error());
  }
  response->set_job_id(created->job_id);
  response->set_stream_topic(stream_topic_for(created->job_id));
  return grpc::Status::OK;
}

grpc::Status SubmissionServiceImpl::GetSubmission(grpc::ServerContext*,
                                                  const cms::v1::GetSubmissionRequest* request,
                                                  cms::v1::GetSubmissionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  auto detail = store_->get_submission(*actor, request->submission_id());
  if (!detail.has_value()) {
    return cms::rpc::to_grpc_status(detail.error());
  }
  auto filled = fill_detail(*actor, *detail, response->mutable_submission());
  if (!filled.has_value()) {
    return cms::rpc::to_grpc_status(filled.error());
  }
  if (detail->submission.active_run_id.has_value()) {
    response->set_last_seq(hub_->last_sequence(detail->submission.id,
                                               *detail->submission.active_run_id));
  }
  if (request->include_source()) {
    auto source = reader_->read_source(detail->submission.source_bucket,
                                       detail->submission.source_key,
                                       detail->submission.source_sha256, MAX_SOURCE_BYTES);
    if (!source.has_value()) {
      return cms::rpc::to_grpc_status(source.error());
    }
    response->set_source_bytes(*source);
  }
  return grpc::Status::OK;
}

grpc::Status SubmissionServiceImpl::ListSubmissions(grpc::ServerContext*,
                                                    const cms::v1::ListSubmissionsRequest* request,
                                                    cms::v1::ListSubmissionsResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  auto filter = ListSubmissionsFilter{};
  filter.principal_id = request->principal_id();
  filter.task_id = request->task_id();
  filter.classroom_id = request->classroom_id();
  filter.assignment_id = request->assignment_id();
  if (request->has_page()) {
    filter.page_size = request->page().page_size() <= 0 ? DEFAULT_PAGE_SIZE
                                                        : request->page().page_size();
    filter.page_token = request->page().page_token();
  }
  auto page = store_->list_submissions(*actor, filter);
  if (!page.has_value()) {
    return cms::rpc::to_grpc_status(page.error());
  }
  for (const auto& detail : page->submissions) {
    auto filled = fill_detail(*actor, detail, response->add_submissions());
    if (!filled.has_value()) {
      return cms::rpc::to_grpc_status(filled.error());
    }
  }
  response->mutable_page_info()->set_has_more(page->has_more);
  response->mutable_page_info()->set_next_page_token(page->next_page_token);
  return grpc::Status::OK;
}

grpc::Status SubmissionServiceImpl::TriggerRejudge(grpc::ServerContext*,
                                                   const cms::v1::TriggerRejudgeRequest* request,
                                                   cms::v1::TriggerRejudgeResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  auto input = TriggerRejudgeInput{};
  input.idempotency_key = request->idempotency_key();
  input.submission_id = request->submission_id();
  input.target_task_ref = cms::judge::wire::TaskVersionRef{
      .task_id = request->target_task_ref().task_id(),
      .task_version = request->target_task_ref().task_version(),
  };
  input.reason = request->reason();
  input.request_id = call->request_id;
  input.traceparent = call->traceparent;
  auto result = store_->trigger_rejudge(*actor, input);
  if (!result.has_value()) {
    return cms::rpc::to_grpc_status(result.error());
  }
  response->set_run_id(result->run_id);
  response->set_run_number(result->run_number);
  return grpc::Status::OK;
}

grpc::Status SubmissionServiceImpl::SetScoringPolicy(
    grpc::ServerContext*, const cms::v1::SetScoringPolicyRequest* request,
    cms::v1::SetScoringPolicyResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  auto scope = scope_kind_token(request->scope_kind());
  if (!scope.has_value()) {
    return cms::rpc::to_grpc_status(scope.error());
  }
  auto mode = to_wire_scoring_mode(request->scoring_mode());
  if (!mode.has_value()) {
    return cms::rpc::to_grpc_status(mode.error());
  }
  auto input = SetScoringPolicyInput{};
  input.idempotency_key = request->idempotency_key();
  input.scope_kind = *scope;
  input.scope_id = request->scope_id();
  input.mode = *mode;
  input.fail_fast_subtask = request->fail_fast_subtask();
  input.expose_full_test_diagnostics = request->expose_full_test_diagnostics();
  input.subtask_weights_json = request->subtask_weights_json();
  input.request_id = call->request_id;
  input.traceparent = call->traceparent;
  auto policy_id = store_->set_scoring_policy(*actor, input);
  if (!policy_id.has_value()) {
    return cms::rpc::to_grpc_status(policy_id.error());
  }
  response->set_policy_id(*policy_id);
  return grpc::Status::OK;
}

grpc::Status SubmissionServiceImpl::StreamJudgeEvents(
    grpc::ServerContext* context, const cms::v1::StreamJudgeEventsRequest* request,
    grpc::ServerWriter<cms::v1::JudgeEvent>* writer) {
  auto call = cms::rpc::require_current_call();
  if (!call.has_value()) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor.has_value()) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  auto detail = store_->get_submission(*actor, request->submission_id());
  if (!detail.has_value()) {
    return cms::rpc::to_grpc_status(detail.error());
  }
  auto run_id = request->run_id();
  if (run_id.empty()) {
    if (!detail->submission.active_run_id.has_value()) {
      return cms::rpc::to_grpc_status(
          Error::make(ErrorCode::not_found, "submission has no active run"));
    }
    run_id = *detail->submission.active_run_id;
  } else {
    const auto found = std::any_of(detail->runs.begin(), detail->runs.end(),
                                   [&](const SubmissionRunRecord& run) { return run.id == run_id; });
    if (!found) {
      return cms::rpc::to_grpc_status(
          Error::make(ErrorCode::not_found, "run does not belong to this submission"));
    }
  }
  const auto subscription =
      hub_->open(request->submission_id(), run_id, request->after_event_seq());
  struct SubscriptionGuard {
    JudgeEventStreamHub* hub;
    std::uint64_t id;
    ~SubscriptionGuard() { hub->close(id); }
  } guard{hub_, subscription};
  while (!context->IsCancelled() && hub_->is_subscribed(subscription)) {
    auto event = hub_->next(subscription, 200);
    if (!event.has_value()) {
      continue;
    }
    auto message = cms::v1::JudgeEvent{};
    fill_event(*event, &message);
    if (!writer->Write(message)) {
      break;
    }
  }
  return grpc::Status::OK;
}

}  // namespace cms::submission
