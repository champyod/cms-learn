#pragma once

#include <string>

#include <grpcpp/grpcpp.h>

#include <cms/db/pg_pool.hpp>
#include <cms/v1/generator.grpc.pb.h>

namespace cms::generate {

/// @brief GeneratorService over mTLS + session-bound PASETO assertions (ADR 0091).
class GeneratorService final : public cms::v1::GeneratorService::Service {
 public:
  explicit GeneratorService(cms::db::PgPool& pool);

  grpc::Status EnqueueGenerationJob(grpc::ServerContext* context,
                                    const cms::v1::EnqueueGenerationJobRequest* request,
                                    cms::v1::EnqueueGenerationJobResponse* response) override;
  grpc::Status GetGenerationJob(grpc::ServerContext* context,
                                const cms::v1::GetGenerationJobRequest* request,
                                cms::v1::GetGenerationJobResponse* response) override;
  grpc::Status CancelGenerationJob(grpc::ServerContext* context,
                                   const cms::v1::CancelGenerationJobRequest* request,
                                   cms::v1::CancelGenerationJobResponse* response) override;
  grpc::Status RecordApproval(grpc::ServerContext* context,
                              const cms::v1::RecordApprovalRequest* request,
                              cms::v1::RecordApprovalResponse* response) override;

 private:
  cms::db::PgPool& pool_;
};

}  // namespace cms::generate
