#pragma once

#include <functional>
#include <string>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/control/audit_ledger.hpp>
#include <cms/control/config_store.hpp>
#include <cms/control/secret_store.hpp>
#include <cms/control/uds_server.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/control.grpc.pb.h>

namespace cms::control {

/// @brief gRPC ControlService implementation over mTLS + verified PASETO assertions.
class ControlServiceImpl final : public cms::v1::ControlService::Service {
 public:
  ControlServiceImpl(ConfigStore& config_store, SecretStore& secret_store,
                     AuditLedger& audit_ledger, const cms::crypto::MasterKeyRing& seal_ring,
                     const cms::crypto::Ed25519Keypair& checkpoint_keypair,
                     std::string checkpoint_key_id,
                     std::function<std::vector<ServiceHealthEntry>()> health_provider);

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
  grpc::Status GetActiveSnapshot(grpc::ServerContext* context,
                                 const cms::v1::GetActiveSnapshotRequest* request,
                                 cms::v1::GetActiveSnapshotResponse* response) override;
  grpc::Status PutSealedSecret(grpc::ServerContext* context,
                               const cms::v1::PutSealedSecretRequest* request,
                               cms::v1::PutSealedSecretResponse* response) override;
  grpc::Status RotateSealKey(grpc::ServerContext* context,
                             const cms::v1::RotateSealKeyRequest* request,
                             cms::v1::RotateSealKeyResponse* response) override;
  grpc::Status AppendAuditEntry(grpc::ServerContext* context,
                                const cms::v1::AppendAuditEntryRequest* request,
                                cms::v1::AppendAuditEntryResponse* response) override;
  grpc::Status ListAuditEntries(grpc::ServerContext* context,
                                const cms::v1::ListAuditEntriesRequest* request,
                                cms::v1::ListAuditEntriesResponse* response) override;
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
  [[nodiscard]] auto resolve_actor(const cms::rpc::VerifiedCall& call) const
      -> Result<cms::authz::ActorContext>;
  [[nodiscard]] auto record_audit(const cms::authz::ActorContext& actor,
                                  const cms::rpc::VerifiedCall& call, std::string_view action,
                                  std::string_view target_kind, std::string_view target_id,
                                  std::string_view outcome, std::string_view metadata_json)
      -> Result<void>;

  ConfigStore& config_store_;
  SecretStore& secret_store_;
  AuditLedger& audit_ledger_;
  const cms::crypto::MasterKeyRing& seal_ring_;
  const cms::crypto::Ed25519Keypair& checkpoint_keypair_;
  std::string checkpoint_key_id_;
  std::function<std::vector<ServiceHealthEntry>()> health_provider_;
};

}  // namespace cms::control
