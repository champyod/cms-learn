#pragma once

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <memory>

#include <cms/db/pg_pool.hpp>
#include <cms/v1/classroom.grpc.pb.h>

#include "submission_gateway.hpp"

namespace cms::classroom {

/// @brief gRPC ClassroomService implementation over the PostgreSQL LMS library.
class ClassroomGrpcService final : public cms::v1::ClassroomService::Service {
 public:
  /// @param pool Shared classroom database pool.
  /// @param submission_gateway Optional submission client used to fetch similarity sources.
  /// @param similarity_deadline Overall budget for one synchronous similarity run.
  ClassroomGrpcService(std::shared_ptr<cms::db::PgPool> pool,
                       std::shared_ptr<SubmissionGateway> submission_gateway,
                       std::chrono::milliseconds similarity_deadline =
                           DEFAULT_SIMILARITY_RUN_DEADLINE);

  grpc::Status CreateOrganization(grpc::ServerContext* context,
                                  const cms::v1::CreateOrganizationRequest* request,
                                  cms::v1::CreateOrganizationResponse* response) override;
  grpc::Status CreateClassroom(grpc::ServerContext* context,
                               const cms::v1::CreateClassroomRequest* request,
                               cms::v1::CreateClassroomResponse* response) override;
  grpc::Status GetClassroom(grpc::ServerContext* context,
                            const cms::v1::GetClassroomRequest* request,
                            cms::v1::GetClassroomResponse* response) override;
  grpc::Status ListClassrooms(grpc::ServerContext* context,
                              const cms::v1::ListClassroomsRequest* request,
                              cms::v1::ListClassroomsResponse* response) override;
  grpc::Status UpsertMember(grpc::ServerContext* context,
                            const cms::v1::UpsertMemberRequest* request,
                            cms::v1::UpsertMemberResponse* response) override;
  grpc::Status ListMembers(grpc::ServerContext* context,
                           const cms::v1::ListMembersRequest* request,
                           cms::v1::ListMembersResponse* response) override;
  grpc::Status BulkImportRosterCsv(grpc::ServerContext* context,
                                   const cms::v1::BulkImportRosterCsvRequest* request,
                                   cms::v1::BulkImportRosterCsvResponse* response) override;
  grpc::Status PostAnnouncement(grpc::ServerContext* context,
                                const cms::v1::PostAnnouncementRequest* request,
                                cms::v1::PostAnnouncementResponse* response) override;
  grpc::Status ListAnnouncements(grpc::ServerContext* context,
                                 const cms::v1::ListAnnouncementsRequest* request,
                                 cms::v1::ListAnnouncementsResponse* response) override;
  grpc::Status CreateAssignment(grpc::ServerContext* context,
                                const cms::v1::CreateAssignmentRequest* request,
                                cms::v1::CreateAssignmentResponse* response) override;
  grpc::Status ListAssignments(grpc::ServerContext* context,
                               const cms::v1::ListAssignmentsRequest* request,
                               cms::v1::ListAssignmentsResponse* response) override;
  grpc::Status GetSubmissionEligibility(
      grpc::ServerContext* context, const cms::v1::GetSubmissionEligibilityRequest* request,
      cms::v1::GetSubmissionEligibilityResponse* response) override;
  grpc::Status SetStudentAccommodation(
      grpc::ServerContext* context, const cms::v1::SetStudentAccommodationRequest* request,
      cms::v1::SetStudentAccommodationResponse* response) override;
  grpc::Status StartOlympiadTimer(grpc::ServerContext* context,
                                  const cms::v1::StartOlympiadTimerRequest* request,
                                  cms::v1::StartOlympiadTimerResponse* response) override;
  grpc::Status GetOlympiadTimer(grpc::ServerContext* context,
                                const cms::v1::GetOlympiadTimerRequest* request,
                                cms::v1::GetOlympiadTimerResponse* response) override;
  grpc::Status GetGradebook(grpc::ServerContext* context,
                            const cms::v1::GetGradebookRequest* request,
                            cms::v1::GetGradebookResponse* response) override;
  grpc::Status ExportGradebookCsv(grpc::ServerContext* context,
                                  const cms::v1::ExportGradebookCsvRequest* request,
                                  cms::v1::ExportGradebookCsvResponse* response) override;
  grpc::Status TriggerSimilarityRun(grpc::ServerContext* context,
                                    const cms::v1::TriggerSimilarityRunRequest* request,
                                    cms::v1::TriggerSimilarityRunResponse* response) override;
  grpc::Status GetSimilarityRun(grpc::ServerContext* context,
                                const cms::v1::GetSimilarityRunRequest* request,
                                cms::v1::GetSimilarityRunResponse* response) override;
  grpc::Status ListSimilarityRuns(grpc::ServerContext* context,
                                  const cms::v1::ListSimilarityRunsRequest* request,
                                  cms::v1::ListSimilarityRunsResponse* response) override;
  grpc::Status RecordSimilarityReviewDecision(
      grpc::ServerContext* context,
      const cms::v1::RecordSimilarityReviewDecisionRequest* request,
      cms::v1::RecordSimilarityReviewDecisionResponse* response) override;

 private:
  std::shared_ptr<cms::db::PgPool> pool_;
  std::shared_ptr<SubmissionGateway> submission_gateway_;
  std::chrono::milliseconds similarity_deadline_;
};

}  // namespace cms::classroom
