#pragma once

#include <grpcpp/grpcpp.h>

#include <memory>

#include <cms/bank/task_bank.hpp>
#include <cms/bank/cache.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/v1/bank.grpc.pb.h>

namespace cms::bank {

/// @brief gRPC BankService implementation over the PostgreSQL task bank library.
class BankGrpcService final : public cms::v1::BankService::Service {
 public:
  /// @brief Binds the service to the task bank facade and shared pool.
  BankGrpcService(std::shared_ptr<TaskBankService> bank, std::shared_ptr<cms::db::PgPool> pool,
                  std::shared_ptr<BankCache> cache = nullptr);

  grpc::Status GetTask(grpc::ServerContext* context, const cms::v1::GetTaskRequest* request,
                       cms::v1::GetTaskResponse* response) override;
  grpc::Status ListTasks(grpc::ServerContext* context, const cms::v1::ListTasksRequest* request,
                         cms::v1::ListTasksResponse* response) override;
  grpc::Status ImportGitTask(grpc::ServerContext* context,
                             const cms::v1::ImportGitTaskRequest* request,
                             cms::v1::ImportGitTaskResponse* response) override;
  grpc::Status UpsertDraftRevision(grpc::ServerContext* context,
                                   const cms::v1::UpsertDraftRevisionRequest* request,
                                   cms::v1::UpsertDraftRevisionResponse* response) override;
  grpc::Status RecordCertification(grpc::ServerContext* context,
                                   const cms::v1::RecordCertificationRequest* request,
                                   cms::v1::RecordCertificationResponse* response) override;
  grpc::Status ApproveTask(grpc::ServerContext* context,
                           const cms::v1::ApproveTaskRequest* request,
                           cms::v1::ApproveTaskResponse* response) override;
  grpc::Status PublishTask(grpc::ServerContext* context,
                           const cms::v1::PublishTaskRequest* request,
                           cms::v1::PublishTaskResponse* response) override;
  grpc::Status SetVisibilityGrant(grpc::ServerContext* context,
                                  const cms::v1::SetVisibilityGrantRequest* request,
                                  cms::v1::SetVisibilityGrantResponse* response) override;
  grpc::Status CheckTaskAccess(grpc::ServerContext* context,
                               const cms::v1::CheckTaskAccessRequest* request,
                               cms::v1::CheckTaskAccessResponse* response) override;
  grpc::Status ListTracks(grpc::ServerContext* context, const cms::v1::ListTracksRequest* request,
                          cms::v1::ListTracksResponse* response) override;
  grpc::Status GetMasteryProfile(grpc::ServerContext* context,
                                 const cms::v1::GetMasteryProfileRequest* request,
                                 cms::v1::GetMasteryProfileResponse* response) override;
  grpc::Status RecommendNextTasks(grpc::ServerContext* context,
                                  const cms::v1::RecommendNextTasksRequest* request,
                                  cms::v1::RecommendNextTasksResponse* response) override;
  grpc::Status RecordOutcomeForMastery(grpc::ServerContext* context,
                                       const cms::v1::RecordOutcomeForMasteryRequest* request,
                                       cms::v1::RecordOutcomeForMasteryResponse* response) override;
  grpc::Status PreviewStatement(grpc::ServerContext* context,
                                const cms::v1::PreviewStatementRequest* request,
                                cms::v1::PreviewStatementResponse* response) override;

 private:
  std::shared_ptr<TaskBankService> bank_;
  std::shared_ptr<cms::db::PgPool> pool_;
  std::shared_ptr<BankCache> cache_;
};

}  // namespace cms::bank
