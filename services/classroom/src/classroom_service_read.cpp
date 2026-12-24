#include "classroom_service.hpp"

#include <cstdint>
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

void fill_assignment(const AssignmentRecord& source, cms::v1::Assignment* target) {
  target->set_assignment_id(source.assignment_id);
  target->set_classroom_id(source.classroom_id);
  target->set_title(source.title);
  target->mutable_task_ref()->set_task_id(source.task_id);
  target->mutable_task_ref()->set_task_version(source.task_version);
  target->set_task_slug(source.task_id);
  target->set_scoring_mode(grpc_util::to_proto_scoring_mode(source.scoring_mode));
  if (source.open_at_us.has_value()) {
    *target->mutable_open_at() = grpc_util::timestamp_from_us(*source.open_at_us);
  }
  if (source.due_at_us.has_value()) {
    *target->mutable_due_at() = grpc_util::timestamp_from_us(*source.due_at_us);
  }
  target->set_late_policy(grpc_util::to_proto_late_policy(source.late_policy));
  target->set_late_penalty_percent_per_day(source.late_penalty_percent_per_day);
  if (source.olympiad_window_seconds.has_value()) {
    target->set_olympiad_window_seconds(*source.olympiad_window_seconds);
  }
  target->set_status(source.status);
  target->set_is_submitted(source.is_submitted);
  target->set_score(source.score);
  target->set_max_score(source.max_score);
  if (source.created_at_us > 0) {
    *target->mutable_created_at() = grpc_util::timestamp_from_us(source.created_at_us);
  }
}

}  // namespace

ClassroomGrpcService::ClassroomGrpcService(std::shared_ptr<cms::db::PgPool> pool,
                                           std::shared_ptr<SubmissionGateway> submission_gateway,
                                           std::chrono::milliseconds similarity_deadline)
    : pool_(std::move(pool)),
      submission_gateway_(std::move(submission_gateway)),
      similarity_deadline_(similarity_deadline) {}

grpc::Status ClassroomGrpcService::GetClassroom(grpc::ServerContext* /*context*/,
                                                const cms::v1::GetClassroomRequest* request,
                                                cms::v1::GetClassroomResponse* response) {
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
  auto classroom = get_classroom(*tx, *actor, request->classroom_id());
  if (!classroom.has_value()) {
    return std_error(classroom.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  response->set_classroom_id(classroom->classroom_id);
  response->set_organization_id(classroom->organization_id);
  response->set_slug(classroom->slug);
  response->set_title(classroom->title);
  response->set_term_label(classroom->term_label);
  response->set_member_count(classroom->member_count);
  if (classroom->role.has_value()) {
    response->set_role(grpc_util::to_proto_role(*classroom->role));
  }
  response->set_description(classroom->description);
  response->set_content_locale(classroom->content_locale);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ListClassrooms(
    grpc::ServerContext* /*context*/, const cms::v1::ListClassroomsRequest* request,
    cms::v1::ListClassroomsResponse* response) {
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
  auto page = list_classrooms(*tx, *actor, request->organization_id(),
                              grpc_util::page_request(request->page()));
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& classroom : page->classrooms) {
    auto* item = response->add_classrooms();
    item->set_classroom_id(classroom.classroom_id);
    item->set_organization_id(classroom.organization_id);
    item->set_slug(classroom.slug);
    item->set_title(classroom.title);
    item->set_term_label(classroom.term_label);
    if (classroom.role.has_value()) {
      item->set_role(grpc_util::to_proto_role(*classroom.role));
    }
    item->set_description(classroom.description);
    item->set_member_count(classroom.member_count);
    item->set_content_locale(classroom.content_locale);
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ListMembers(grpc::ServerContext* /*context*/,
                                               const cms::v1::ListMembersRequest* request,
                                               cms::v1::ListMembersResponse* response) {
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
  auto page = list_members(*tx, *actor, request->classroom_id(),
                           grpc_util::page_request(request->page()));
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& member : page->members) {
    auto* item = response->add_members();
    item->set_principal_id(member.principal_id);
    item->set_display_name(member.display_name);
    item->set_role(grpc_util::to_proto_role(member.role));
    item->set_is_external(member.is_external);
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ListAnnouncements(
    grpc::ServerContext* /*context*/, const cms::v1::ListAnnouncementsRequest* request,
    cms::v1::ListAnnouncementsResponse* response) {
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
  auto page = list_announcements(*tx, *actor, request->classroom_id(),
                                 grpc_util::page_request(request->page()));
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& announcement : page->announcements) {
    auto* item = response->add_announcements();
    item->set_announcement_id(announcement.announcement_id);
    item->set_author_principal_id(announcement.author_principal_id);
    item->set_author_display_name(announcement.author_display_name);
    item->set_title(announcement.title);
    item->set_body_html(announcement.body_html);
    item->set_pinned(announcement.pinned);
    *item->mutable_posted_at() = grpc_util::timestamp_from_us(announcement.posted_at_us);
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ListAssignments(
    grpc::ServerContext* /*context*/, const cms::v1::ListAssignmentsRequest* request,
    cms::v1::ListAssignmentsResponse* response) {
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
  std::string principal_id = request->principal_id();
  if (principal_id.empty() && actor->kind == authz::ActorKind::learner) {
    principal_id = actor->principal_id;
  }
  auto page = list_assignments_for_learner(*tx, *actor, request->classroom_id(),
                                           grpc_util::page_request(request->page()),
                                           principal_id);
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& assignment : page->assignments) {
    fill_assignment(assignment, response->add_assignments());
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::GetOlympiadTimer(
    grpc::ServerContext* /*context*/, const cms::v1::GetOlympiadTimerRequest* request,
    cms::v1::GetOlympiadTimerResponse* response) {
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
  auto timer = get_olympiad_timer(*tx, *actor, request->assignment_id(),
                                  request->principal_id());
  if (!timer.has_value()) {
    return std_error(timer.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  response->set_timer_session_id(timer->timer_session_id);
  *response->mutable_started_at() = grpc_util::timestamp_from_us(timer->started_at_us);
  *response->mutable_ends_at() = grpc_util::timestamp_from_us(timer->ends_at_us);
  response->set_active(timer->is_active);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::GetGradebook(grpc::ServerContext* /*context*/,
                                                const cms::v1::GetGradebookRequest* request,
                                                cms::v1::GetGradebookResponse* response) {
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
  auto page = get_gradebook(*tx, *actor, request->classroom_id(),
                            grpc_util::page_request(request->page()));
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& assignment : page->assignments) {
    auto* item = response->add_assignments();
    item->set_assignment_id(assignment.assignment_id);
    item->set_classroom_id(assignment.classroom_id);
    item->set_title(assignment.title);
    item->mutable_task_ref()->set_task_id(assignment.task_id);
    item->mutable_task_ref()->set_task_version(assignment.task_version);
    item->set_task_slug(assignment.task_id);
    item->set_scoring_mode(grpc_util::to_proto_scoring_mode(assignment.scoring_mode));
    item->set_late_policy(grpc_util::to_proto_late_policy(assignment.late_policy));
    item->set_late_penalty_percent_per_day(assignment.late_penalty_percent_per_day);
    if (assignment.open_at_us.has_value()) {
      *item->mutable_open_at() = grpc_util::timestamp_from_us(*assignment.open_at_us);
    }
    if (assignment.due_at_us.has_value()) {
      *item->mutable_due_at() = grpc_util::timestamp_from_us(*assignment.due_at_us);
    }
    if (assignment.olympiad_window_seconds.has_value()) {
      item->set_olympiad_window_seconds(*assignment.olympiad_window_seconds);
    }
    item->set_status(assignment.status);
    item->set_max_score(assignment.max_score);
  }
  for (const auto& row : page->rows) {
    auto* item = response->add_rows();
    item->set_principal_id(row.principal_id);
    item->set_display_name(row.display_name);
    for (const auto& cell : row.cells) {
      auto* target = item->add_cells();
      target->set_assignment_id(cell.assignment_id);
      target->set_in_window_score(cell.in_window_score);
      target->set_upsolve_score(cell.upsolve_score);
      target->set_final_score(cell.final_score);
      target->set_late(cell.is_late);
      target->set_max_score(cell.max_score);
    }
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ExportGradebookCsv(
    grpc::ServerContext* /*context*/, const cms::v1::ExportGradebookCsvRequest* request,
    cms::v1::ExportGradebookCsvResponse* response) {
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
  auto csv = export_gradebook_csv(*tx, *actor, request->classroom_id());
  if (!csv.has_value()) {
    return std_error(csv.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  response->set_csv_bytes(csv->csv);
  response->set_filename(csv->filename);
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::GetSimilarityRun(
    grpc::ServerContext* /*context*/, const cms::v1::GetSimilarityRunRequest* request,
    cms::v1::GetSimilarityRunResponse* response) {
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
  auto view = get_similarity_run(*tx, *actor, request->run_id(),
                                 grpc_util::page_request(request->page()));
  if (!view.has_value()) {
    return std_error(view.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  response->set_run_id(view->run_id);
  response->set_status(grpc_util::to_proto_run_status(view->status));
  for (const auto& pair : view->pairs) {
    auto* item = response->add_pairs();
    item->set_pair_id(pair.pair_id);
    item->set_left_submission_id(pair.left_submission_id);
    item->set_right_submission_id(pair.right_submission_id);
    item->set_left_principal_id(pair.left_principal_id);
    item->set_right_principal_id(pair.right_principal_id);
    item->set_similarity_score(pair.similarity_score);
    item->set_idf_filtered_overlap(pair.idf_filtered_overlap);
    item->set_review_status(grpc_util::to_proto_review_status(pair.review_status));
    item->set_method("winnowing");
    for (const auto& highlight : pair.highlights) {
      auto* span = item->add_highlights();
      span->set_left_start_line(highlight.left_start_line);
      span->set_left_end_line(highlight.left_end_line);
      span->set_right_start_line(highlight.right_start_line);
      span->set_right_end_line(highlight.right_end_line);
    }
  }
  for (const auto& cluster : view->clusters) {
    auto* item = response->add_clusters();
    item->set_cluster_id(cluster.cluster_id);
    for (const auto& principal : cluster.principal_ids) {
      item->add_principal_ids(principal);
    }
    item->set_max_pair_score(cluster.max_pair_score);
  }
  grpc_util::fill_page_info(view->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

grpc::Status ClassroomGrpcService::ListSimilarityRuns(
    grpc::ServerContext* /*context*/, const cms::v1::ListSimilarityRunsRequest* request,
    cms::v1::ListSimilarityRunsResponse* response) {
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
  auto page = list_similarity_runs(*tx, *actor, request->classroom_id(),
                                   request->assignment_id(),
                                   grpc_util::page_request(request->page()));
  if (!page.has_value()) {
    return std_error(page.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  for (const auto& run : page->runs) {
    auto* item = response->add_runs();
    item->set_run_id(run.run_id);
    item->set_classroom_id(run.classroom_id);
    item->set_assignment_id(run.assignment_id);
    item->set_status(grpc_util::to_proto_run_status(run.status));
    item->set_corpus_size(run.corpus_size);
    item->set_pair_count(run.pair_count);
    item->set_cluster_count(run.cluster_count);
    if (run.created_at_us.has_value()) {
      *item->mutable_created_at() = grpc_util::timestamp_from_us(*run.created_at_us);
    }
    if (run.completed_at_us.has_value()) {
      *item->mutable_completed_at() = grpc_util::timestamp_from_us(*run.completed_at_us);
    }
  }
  grpc_util::fill_page_info(page->page_info, response->mutable_page_info());
  return grpc::Status::OK;
}

}  // namespace cms::classroom
