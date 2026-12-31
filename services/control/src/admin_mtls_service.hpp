#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/authz/policy.hpp>
#include <cms/control/uds_server.hpp>
#include <cms/v1/admin_uds.grpc.pb.h>

namespace cms::control {

/// @brief Loopback mTLS AdminUdsService enforcing cms-ops-<name> operator SANs and roles.
class AdminMtlsService final : public cms::v1::AdminUdsService::Service {
 public:
  AdminMtlsService(std::vector<std::string> ops_ro_sans,
                   std::vector<std::string> ops_admin_sans, UdsServerHandlers handlers);

  grpc::Status WhoAmI(grpc::ServerContext* context, const cms::v1::WhoAmIRequest* request,
                      cms::v1::WhoAmIResponse* response) override;
  grpc::Status PlanConfig(grpc::ServerContext* context,
                          const cms::v1::PlanConfigRequest* request,
                          cms::v1::PlanConfigResponse* response) override;
  grpc::Status DiffConfig(grpc::ServerContext* context,
                          const cms::v1::DiffConfigRequest* request,
                          cms::v1::DiffConfigResponse* response) override;
  grpc::Status ApplyConfig(grpc::ServerContext* context,
                           const cms::v1::ApplyConfigRequest* request,
                           cms::v1::ApplyConfigResponse* response) override;
  grpc::Status RollbackConfig(grpc::ServerContext* context,
                              const cms::v1::RollbackConfigRequest* request,
                              cms::v1::RollbackConfigResponse* response) override;
  grpc::Status RotateSealKey(grpc::ServerContext* context,
                             const cms::v1::RotateSealKeyRequest* request,
                             cms::v1::RotateSealKeyResponse* response) override;
  grpc::Status VerifyAuditChain(grpc::ServerContext* context,
                                const cms::v1::VerifyAuditChainRequest* request,
                                cms::v1::VerifyAuditChainResponse* response) override;
  grpc::Status CreateAuditCheckpoint(grpc::ServerContext* context,
                                     const cms::v1::CreateAuditCheckpointRequest* request,
                                     cms::v1::CreateAuditCheckpointResponse* response) override;
  grpc::Status GetServiceHealth(grpc::ServerContext* context,
                                const cms::v1::GetServiceHealthRequest* request,
                                cms::v1::GetServiceHealthResponse* response) override;

 private:
  struct OperatorAccess {
    std::string san;
    bool authorized{false};
    bool is_admin{false};
    cms::authz::CapabilityMask caps;
  };

  [[nodiscard]] auto resolve_operator(grpc::ServerContext* context, bool require_admin) const
      -> Result<OperatorAccess>;
  [[nodiscard]] auto build_actor(const OperatorAccess& access) const
      -> cms::authz::ActorContext;
  [[nodiscard]] auto request_context(grpc::ServerContext* context) const -> MutationCallContext;
  [[nodiscard]] auto record_audit(const cms::authz::ActorContext& actor,
                                  const OperatorAccess& access, std::string_view action,
                                  std::string_view target_kind, std::string_view target_id,
                                  std::string_view outcome, std::string_view metadata_json,
                                  const MutationCallContext& call) const -> Result<void>;

  std::vector<std::string> ops_ro_sans_;
  std::vector<std::string> ops_admin_sans_;
  UdsServerHandlers handlers_;
};

/// @brief All AdminUdsService method paths exempt from assertion metadata.
[[nodiscard]] auto admin_uds_exempt_methods() -> std::vector<std::string>;

}  // namespace cms::control
