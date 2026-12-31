#include "classroom_service.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <cms/classroom/gradebook_timer.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/classroom/similarity_engine.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/status.hpp>

#include "grpc_util.hpp"

namespace cms::classroom {
namespace {

auto std_error(const Error& error) -> grpc::Status { return rpc::to_grpc_status(error); }

auto authenticated_actor() -> Result<authz::ActorContext> {
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std::unexpected(call.error());
  }
  return grpc_util::actor_from_call(*call);
}

auto commit_tx(db::PgTransaction& tx) -> grpc::Status {
  auto committed = tx.commit();
  if (!committed.has_value()) {
    return std_error(committed.error());
  }
  return grpc::Status::OK;
}

auto parse_counts(std::string_view stored) -> std::array<std::int32_t, 3> {
  std::array<std::int32_t, 3> counts{};
  std::size_t start = 0;
  for (std::size_t i = 0; i < counts.size() && start <= stored.size(); ++i) {
    const std::size_t colon = stored.find(':', start);
    const std::string_view part =
        colon == std::string_view::npos ? stored.substr(start) : stored.substr(start, colon - start);
    std::int32_t value = 0;
    const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), value);
    if (ec != std::errc{}) {
      value = 0;
    }
    (void)ptr;
    counts[i] = value;
    if (colon == std::string_view::npos) {
      break;
    }
    start = colon + 1U;
  }
  return counts;
}

}  // namespace

grpc::Status ClassroomGrpcService::CreateOrganization(
    grpc::ServerContext* /*context*/, const cms::v1::CreateOrganizationRequest* request,
    cms::v1::CreateOrganizationResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  NewOrganization input;
  input.idempotency_key = request->idempotency_key();
  input.slug = request->slug();
  input.name = request->name();
  if (!request->oidc_domain().empty()) {
    input.oidc_domain = request->oidc_domain();
  }
  auto id = create_organization(*tx, *actor, input);
  if (!id.has_value()) {
    return std_error(id.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_organization_id(*id);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::CreateClassroom(
    grpc::ServerContext* /*context*/, const cms::v1::CreateClassroomRequest* request,
    cms::v1::CreateClassroomResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  NewClassroom input;
  input.idempotency_key = request->idempotency_key();
  input.organization_id = request->organization_id();
  input.slug = request->slug();
  input.title = request->title();
  input.term_label = request->term_label();
  input.description = request->description();
  input.content_locale = request->content_locale().empty() ? "en" : request->content_locale();
  auto id = create_classroom(*tx, *actor, input);
  if (!id.has_value()) {
    return std_error(id.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_classroom_id(*id);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::UpsertMember(grpc::ServerContext* /*context*/,
                                                const cms::v1::UpsertMemberRequest* request,
                                                cms::v1::UpsertMemberResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto role = grpc_util::parse_role(request->role());
  if (!role.has_value()) {
    return std_error(role.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  const std::string digest = "UpsertMember\n" + request->classroom_id() + "\n" +
                             request->principal_id() + "\n" +
                             std::string{role_to_string(*role)} + "\n" + request->display_name() +
                             "\n" + (request->is_external() ? "1" : "0");
  auto claim = claim_idempotency(*tx, *actor, "UpsertMember", request->idempotency_key(), digest);
  if (!claim.has_value()) {
    return std_error(claim.error());
  }
  if (claim->is_replay) {
    if (auto status = commit_tx(*tx); !status.ok()) {
      return status;
    }
    response->set_created(claim->resource_id == "1");
    return grpc::Status::OK;
  }
  auto result = upsert_member(*tx, *actor, request->classroom_id(), request->principal_id(),
                              *role, request->display_name(),
                              std::optional<bool>{request->is_external()});
  if (!result.has_value()) {
    return std_error(result.error());
  }
  if (auto finished = finish_idempotency(*tx, *claim, result->created ? "1" : "0");
      !finished.has_value()) {
    return std_error(finished.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_created(result->created);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::BulkImportRosterCsv(
    grpc::ServerContext* /*context*/, const cms::v1::BulkImportRosterCsvRequest* request,
    cms::v1::BulkImportRosterCsvResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  IdempotencyClaim claim;
  if (!request->dry_run() && !request->idempotency_key().empty()) {
    auto claimed = claim_idempotency(*tx, *actor, "BulkImportRosterCsv", request->idempotency_key(),
                                     std::string{request->classroom_id()} + "\n" +
                                         std::string{request->csv_bytes()});
    if (!claimed.has_value()) {
      return std_error(claimed.error());
    }
    claim = *claimed;
    if (claim.is_replay) {
      if (auto status = commit_tx(*tx); !status.ok()) {
        return status;
      }
      const auto counts = parse_counts(claim.resource_id);
      response->set_processed_rows(counts[0]);
      response->set_added_count(counts[1]);
      response->set_updated_count(counts[2]);
      return grpc::Status::OK;
    }
  }
  auto outcome = bulk_import_roster_csv(*tx, *actor, request->classroom_id(),
                                       std::string_view{request->csv_bytes()},
                                       request->dry_run());
  if (!outcome.has_value()) {
    return std_error(outcome.error());
  }
  if (!request->dry_run() && outcome->was_applied && !claim.key.empty()) {
    const std::string resource = std::to_string(outcome->processed_rows) + ":" +
                                 std::to_string(outcome->added_count) + ":" +
                                 std::to_string(outcome->updated_count);
    if (auto finished = finish_idempotency(*tx, claim, resource); !finished.has_value()) {
      return std_error(finished.error());
    }
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_processed_rows(outcome->processed_rows);
  response->set_added_count(outcome->added_count);
  response->set_updated_count(outcome->updated_count);
  for (const auto& row_error : outcome->row_errors) {
    response->add_row_errors(row_error);
  }
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::PostAnnouncement(
    grpc::ServerContext* /*context*/, const cms::v1::PostAnnouncementRequest* request,
    cms::v1::PostAnnouncementResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  NewAnnouncement input{.idempotency_key = request->idempotency_key(),
                        .classroom_id = request->classroom_id(),
                        .title = request->title(),
                        .body_markdown = request->body_markdown(),
                        .pinned = request->pinned(),
                        .body_html = request->body_html()};
  auto id = post_announcement(*tx, *actor, input);
  if (!id.has_value()) {
    return std_error(id.error());
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(*id)};
  auto posted = tx->exec_params(
      "SELECT trunc(extract(epoch from posted_at) * 1000000)::bigint::text"
      "  FROM announcements WHERE id = $1::uuid",
      params);
  if (!posted.has_value()) {
    return std_error(posted.error());
  }
  if (posted->row_count() == 0) {
    return std_error(Error::make(ErrorCode::internal, "announcement row missing after insert"));
  }
  auto posted_us = parse_db_int64(posted->text(0, 0));
  if (!posted_us.has_value()) {
    return std_error(posted_us.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_announcement_id(*id);
  *response->mutable_posted_at() = grpc_util::timestamp_from_us(*posted_us);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::CreateAssignment(
    grpc::ServerContext* /*context*/, const cms::v1::CreateAssignmentRequest* request,
    cms::v1::CreateAssignmentResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto open_at = grpc_util::optional_us_from_timestamp(request->open_at(),
                                                       request->has_open_at());
  if (!open_at.has_value()) {
    return std_error(open_at.error());
  }
  auto due_at = grpc_util::optional_us_from_timestamp(request->due_at(), request->has_due_at());
  if (!due_at.has_value()) {
    return std_error(due_at.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  NewAssignment input;
  input.idempotency_key = request->idempotency_key();
  input.classroom_id = request->classroom_id();
  input.title = request->title();
  input.task_id = request->task_ref().task_id();
  input.task_version = request->task_ref().task_version();
  input.scoring_mode = grpc_util::parse_scoring_mode(request->scoring_mode());
  input.open_at_us = *open_at;
  input.due_at_us = *due_at;
  input.late_policy = grpc_util::parse_late_policy(request->late_policy());
  input.late_penalty_percent_per_day = request->late_penalty_percent_per_day();
  if (request->has_olympiad_window_seconds()) {
    input.olympiad_window_seconds = request->olympiad_window_seconds();
  }
  auto id = create_assignment(*tx, *actor, input);
  if (!id.has_value()) {
    return std_error(id.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_assignment_id(*id);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::SetStudentAccommodation(
    grpc::ServerContext* /*context*/, const cms::v1::SetStudentAccommodationRequest* request,
    cms::v1::SetStudentAccommodationResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto extended = grpc_util::optional_us_from_timestamp(request->extended_due_at(),
                                                        request->has_extended_due_at());
  if (!extended.has_value()) {
    return std_error(extended.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  SetAccommodation input;
  input.idempotency_key = request->idempotency_key();
  input.assignment_id = request->assignment_id();
  input.principal_id = request->principal_id();
  input.extra_time_seconds =
      request->has_extra_time_seconds() ? request->extra_time_seconds() : 0;
  input.extended_due_at_us = *extended;
  input.reason = request->reason();
  auto id = set_student_accommodation(*tx, *actor, input);
  if (!id.has_value()) {
    return std_error(id.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_accommodation_id(*id);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::StartOlympiadTimer(
    grpc::ServerContext* /*context*/, const cms::v1::StartOlympiadTimerRequest* request,
    cms::v1::StartOlympiadTimerResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  auto timer = start_olympiad_timer(*tx, *actor,
                                    {.idempotency_key = request->idempotency_key(),
                                     .assignment_id = request->assignment_id(),
                                     .principal_id = request->principal_id()});
  if (!timer.has_value()) {
    return std_error(timer.error());
  }
  if (auto status = commit_tx(*tx); !status.ok()) {
    return status;
  }
  response->set_timer_session_id(timer->timer_session_id);
  *response->mutable_started_at() = grpc_util::timestamp_from_us(timer->started_at_us);
  *response->mutable_ends_at() = grpc_util::timestamp_from_us(timer->ends_at_us);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::RecordSimilarityReviewDecision(
    grpc::ServerContext* /*context*/,
    const cms::v1::RecordSimilarityReviewDecisionRequest* request,
    cms::v1::RecordSimilarityReviewDecisionResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  auto status = grpc_util::parse_review_status(request->review_status());
  if (!status.has_value()) {
    return std_error(status.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std_error(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std_error(tx.error());
  }
  if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
    return std_error(hydrated.error());
  }
  const std::string digest = "RecordSimilarityReviewDecision\n" + request->pair_id() + "\n" +
                             std::string{review_status_to_string(*status)} + "\n" +
                             request->note();
  auto claim = claim_idempotency(*tx, *actor, "RecordSimilarityReviewDecision",
                                 request->idempotency_key(), digest);
  if (!claim.has_value()) {
    return std_error(claim.error());
  }
  if (claim->is_replay) {
    if (auto committed = commit_tx(*tx); !committed.ok()) {
      return committed;
    }
    response->set_recorded(true);
    return grpc::Status::OK;
  }
  auto recorded = record_similarity_review_decision(*tx, *actor, request->pair_id(), *status,
                                                    request->note());
  if (!recorded.has_value()) {
    return std_error(recorded.error());
  }
  if (auto finished = finish_idempotency(*tx, *claim, request->pair_id());
      !finished.has_value()) {
    return std_error(finished.error());
  }
  if (auto committed = commit_tx(*tx); !committed.ok()) {
    return committed;
  }
  response->set_recorded(true);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::TriggerSimilarityRun(
    grpc::ServerContext* /*context*/, const cms::v1::TriggerSimilarityRunRequest* request,
    cms::v1::TriggerSimilarityRunResponse* response) {
  auto actor = authenticated_actor();
  if (!actor.has_value()) {
    return std_error(actor.error());
  }
  if (pool_ == nullptr) {
    return std_error(Error::make(ErrorCode::unavailable, "classroom pool is null"));
  }
  SimilarityRunRequest input;
  input.idempotency_key = request->idempotency_key();
  input.classroom_id = request->classroom_id();
  input.assignment_id = request->assignment_id();
  for (const auto language : request->languages()) {
    auto parsed = grpc_util::parse_source_language(static_cast<cms::v1::LanguageId>(language));
    if (!parsed.has_value()) {
      return std_error(parsed.error());
    }
    input.languages.push_back(*parsed);
  }
  input.min_score_threshold = request->min_score_threshold();
  if (request->has_winnow_kgram()) {
    input.winnow_kgram = request->winnow_kgram();
  }
  if (request->has_winnow_window()) {
    input.winnow_window = request->winnow_window();
  }
  SimilarityRunTicket ticket;
  {
    auto conn = pool_->acquire();
    if (!conn.has_value()) {
      return std_error(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx.has_value()) {
      return std_error(tx.error());
    }
    if (auto hydrated = hydrate_actor_memberships(*tx, *actor); !hydrated.has_value()) {
      return std_error(hydrated.error());
    }
    auto queued = trigger_similarity_run(*tx, *actor, input);
    if (!queued.has_value()) {
      return std_error(queued.error());
    }
    if (auto committed = commit_tx(*tx); !committed.ok()) {
      return committed;
    }
    ticket = *queued;
  }
  response->set_run_id(ticket.run_id);
  response->set_status(grpc_util::to_proto_run_status(ticket.status));
  if (ticket.status != SimilarityRunStatus::queued || submission_gateway_ == nullptr) {
    return grpc::Status::OK;
  }
  const auto fail_ticket = [&]() {
    auto conn = pool_->acquire();
    if (conn.has_value()) {
      auto tx = db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        static_cast<void>(mark_similarity_run_failed(*tx, ticket.run_id));
        static_cast<void>(tx->commit());
      }
    }
  };
  const auto run_deadline =
      std::chrono::steady_clock::now() + similarity_deadline_;
  const auto deadline_message = [&]() {
    return "similarity run deadline exceeded after " +
           std::to_string(similarity_deadline_.count()) + "ms";
  };
  auto fetched = submission_gateway_->fetch_assignment_sources(
      input.classroom_id, input.assignment_id, input.languages, run_deadline);
  if (!fetched.has_value()) {
    fail_ticket();
    return std_error(fetched.error());
  }
  if (fetched->deadline_exceeded) {
    fail_ticket();
    response->set_status(cms::v1::SIMILARITY_RUN_STATUS_FAILED);
    return grpc::Status(grpc::StatusCode::DEADLINE_EXCEEDED, deadline_message());
  }
  if (fetched->limit_exceeded) {
    fail_ticket();
    response->set_status(cms::v1::SIMILARITY_RUN_STATUS_FAILED);
    return grpc::Status(grpc::StatusCode::RESOURCE_EXHAUSTED, fetched->limit_message);
  }
  authz::ActorContext service_actor;
  service_actor.principal_id = "cms-classroom";
  service_actor.kind = authz::ActorKind::service;
  service_actor.service_name = "classroom";
  service_actor.effective_caps.grant(authz::Capability::similarity_review);
  const std::vector<StarterTemplate> templates;
  auto executed = execute_similarity_run_within(*pool_, service_actor, ticket.run_id,
                                                fetched->sources, templates, run_deadline);
  if (!executed.has_value()) {
    response->set_status(cms::v1::SIMILARITY_RUN_STATUS_FAILED);
    if (executed.error().message.starts_with("similarity run deadline")) {
      return grpc::Status(grpc::StatusCode::DEADLINE_EXCEEDED, deadline_message());
    }
    if (executed.error().code == ErrorCode::invalid_argument &&
        (executed.error().message.starts_with("similarity cohort") ||
         executed.error().message.starts_with("similarity source"))) {
      return grpc::Status(grpc::StatusCode::RESOURCE_EXHAUSTED, executed.error().message);
    }
    return std_error(executed.error());
  }
  response->set_status(cms::v1::SIMILARITY_RUN_STATUS_COMPLETED);
  return grpc::Status::OK;
}

}  // namespace cms::classroom
