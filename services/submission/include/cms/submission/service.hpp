#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <grpcpp/grpcpp.h>

#include <cms/authz/policy.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/submission/judge_stream.hpp>
#include <cms/submission/service_clients.hpp>
#include <cms/submission/submission_store.hpp>
#include <cms/v1/submission.grpc.pb.h>

namespace cms::submission {

/// @brief Fills a zero `task_archive_ref.size_bytes` from an object-store HEAD stat.
///
/// Bank usually supplies `archive_size_bytes`; when it is zero the exact length comes from the
/// store's Content-Length (bounded, no body download) and the judge verifies the archive digest
/// against the bank-recorded SHA-256 when it fetches the bundle.
/// @param ref Task archive reference; its size is set only when the bank supplied zero.
/// @param reader Object reader used to stat the archive length.
/// @return Success, or the reader's not_found/unavailable/invalid_argument failure.
[[nodiscard]] auto resolve_task_archive_ref(cms::judge::wire::ObjectRef& ref,
                                            SourceObjectReader& reader) -> Result<void>;

/// @brief SubmissionService gRPC implementation over mTLS assertions and the submission store.
class SubmissionServiceImpl final : public cms::v1::SubmissionService::Service {
 public:
  SubmissionServiceImpl(SubmissionStore& store, SourceObjectReader& reader, BankGradingSource& bank,
                        ClassroomEligibilitySource& classroom, JudgeEventStreamHub& hub);

  grpc::Status CreateSubmission(grpc::ServerContext* context,
                                const cms::v1::CreateSubmissionRequest* request,
                                cms::v1::CreateSubmissionResponse* response) override;
  grpc::Status GetSubmission(grpc::ServerContext* context,
                             const cms::v1::GetSubmissionRequest* request,
                             cms::v1::GetSubmissionResponse* response) override;
  grpc::Status ListSubmissions(grpc::ServerContext* context,
                               const cms::v1::ListSubmissionsRequest* request,
                               cms::v1::ListSubmissionsResponse* response) override;
  grpc::Status TriggerRejudge(grpc::ServerContext* context,
                              const cms::v1::TriggerRejudgeRequest* request,
                              cms::v1::TriggerRejudgeResponse* response) override;
  grpc::Status SetScoringPolicy(grpc::ServerContext* context,
                                const cms::v1::SetScoringPolicyRequest* request,
                                cms::v1::SetScoringPolicyResponse* response) override;
  grpc::Status StreamJudgeEvents(grpc::ServerContext* context,
                                 const cms::v1::StreamJudgeEventsRequest* request,
                                 grpc::ServerWriter<cms::v1::JudgeEvent>* writer) override;

 private:
  [[nodiscard]] static auto resolve_actor(const cms::rpc::VerifiedCall& call)
      -> Result<cms::authz::ActorContext>;
  [[nodiscard]] auto fill_run(const cms::authz::ActorContext& actor,
                              const SubmissionRunRecord& run, cms::v1::SubmissionRun* out)
      -> Result<void>;
  [[nodiscard]] auto fill_detail(const cms::authz::ActorContext& actor,
                                 const SubmissionDetail& detail, cms::v1::SubmissionDetail* out)
      -> Result<void>;

  SubmissionStore* store_;
  SourceObjectReader* reader_;
  BankGradingSource* bank_;
  ClassroomEligibilitySource* classroom_;
  JudgeEventStreamHub* hub_;
};

}  // namespace cms::submission
