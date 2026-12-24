#include "classroom_service.hpp"

#include <cms/classroom/gradebook_timer.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/status.hpp>

#include "grpc_util.hpp"

namespace cms::classroom {
namespace {

auto std_error(const Error& error) -> grpc::Status { return rpc::to_grpc_status(error); }

}  // namespace

grpc::Status ClassroomGrpcService::GetSubmissionEligibility(
    grpc::ServerContext* /*context*/, const cms::v1::GetSubmissionEligibilityRequest* request,
    cms::v1::GetSubmissionEligibilityResponse* response) {
  auto call = rpc::require_current_call();
  if (!call.has_value()) {
    return std_error(call.error());
  }
  auto actor = grpc_util::actor_from_call(*call);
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
  auto verdict = evaluate_submission_eligibility(*tx, *actor, request->classroom_id(),
                                                 request->assignment_id(),
                                                 request->principal_id());
  if (!verdict.has_value()) {
    return std_error(verdict.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std_error(committed.error());
  }
  response->set_allowed(verdict->allowed);
  response->set_in_olympiad_window(verdict->in_olympiad_window);
  response->set_late_policy(grpc_util::to_proto_late_policy(verdict->late_policy));
  if (verdict->deadline_at_us.has_value()) {
    *response->mutable_deadline_at() = grpc_util::timestamp_from_us(*verdict->deadline_at_us);
  }
  response->set_extra_time_seconds(verdict->extra_time_seconds);
  if (verdict->extended_due_at_us.has_value()) {
    *response->mutable_extended_due_at() =
        grpc_util::timestamp_from_us(*verdict->extended_due_at_us);
  }
  response->set_denial_code(verdict->denial_code);
  return grpc::Status::OK;
}

}  // namespace cms::classroom
