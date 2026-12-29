#include "admin_mtls_service.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include <cms/rpc/status.hpp>

#include "json_util.hpp"
#include "time_util.hpp"

namespace cms::control {
namespace {

auto is_operator_san(std::string_view san) noexcept -> bool {
  constexpr std::string_view PREFIX = "cms-ops-";
  if (!san.starts_with(PREFIX) || san.size() <= PREFIX.size()) {
    return false;
  }
  for (const char ch : san.substr(PREFIX.size())) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

auto contains(const std::vector<std::string>& list, std::string_view value) -> bool {
  return std::find(list.begin(), list.end(), value) != list.end();
}

auto fill_caps(cms::authz::CapabilityMask mask, google::protobuf::RepeatedField<int>* target) {
  for (const auto& entry : cms::authz::CAPABILITY_TABLE) {
    if (mask.has(entry.capability)) {
      target->Add(static_cast<int>(entry.capability) + 1);
    }
  }
}

void fill_diff(const ConfigDiffEntry& diff, cms::v1::ConfigDiffEntry* out) {
  out->set_key(diff.key);
  out->set_old_value_json(diff.old_value_json);
  out->set_new_value_json(diff.new_value_json);
  out->set_requires_restart(diff.requires_restart);
}

auto metadata_value(grpc::ServerContext* context, std::string_view key) -> std::string {
  if (context == nullptr) {
    return {};
  }
  const auto& metadata = context->client_metadata();
  const auto it = metadata.find(std::string{key});
  if (it == metadata.end()) {
    return {};
  }
  return std::string{it->second.data(), it->second.size()};
}

auto peer_operator_san(grpc::ServerContext* context) -> Result<std::string> {
  if (context == nullptr || context->auth_context() == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "missing operator mTLS auth context"));
  }
  const auto identities = context->auth_context()->GetPeerIdentity();
  if (identities.size() != 1) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "operator certificate must carry exactly one SAN"));
  }
  std::string san{identities.front().data(), identities.front().size()};
  if (!is_operator_san(san)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "operator SAN must match cms-ops-<name>"));
  }
  return san;
}

}  // namespace

auto admin_uds_exempt_methods() -> std::vector<std::string> {
  return {
      "/cms.v1.AdminUdsService/WhoAmI",
      "/cms.v1.AdminUdsService/PlanConfig",
      "/cms.v1.AdminUdsService/DiffConfig",
      "/cms.v1.AdminUdsService/ApplyConfig",
      "/cms.v1.AdminUdsService/RollbackConfig",
      "/cms.v1.AdminUdsService/RotateSealKey",
      "/cms.v1.AdminUdsService/VerifyAuditChain",
      "/cms.v1.AdminUdsService/CreateAuditCheckpoint",
      "/cms.v1.AdminUdsService/GetServiceHealth",
  };
}

AdminMtlsService::AdminMtlsService(std::vector<std::string> ops_ro_sans,
                                   std::vector<std::string> ops_admin_sans,
                                   UdsServerHandlers handlers)
    : ops_ro_sans_(std::move(ops_ro_sans)),
      ops_admin_sans_(std::move(ops_admin_sans)),
      handlers_(std::move(handlers)) {}

auto AdminMtlsService::resolve_operator(grpc::ServerContext* context, bool require_admin) const
    -> Result<OperatorAccess> {
  auto san = peer_operator_san(context);
  if (!san) {
    return std::unexpected(san.error());
  }
  OperatorAccess access;
  access.san = *san;
  const bool in_ro = contains(ops_ro_sans_, *san);
  const bool in_admin = contains(ops_admin_sans_, *san);
  access.authorized = in_ro || in_admin;
  access.is_admin = in_admin;
  if (!access.authorized) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "operator SAN is not in the configured roles"));
  }
  if (require_admin && !in_admin) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "operator role requires an ops-admin SAN"));
  }
  access.caps.grant(cms::authz::Capability::settings_read);
  access.caps.grant(cms::authz::Capability::audit_read);
  access.caps.grant(cms::authz::Capability::infra_read);
  if (in_admin) {
    access.caps.grant(cms::authz::Capability::settings_write);
    access.caps.grant(cms::authz::Capability::settings_secret_write);
  }
  return access;
}

auto AdminMtlsService::build_actor(const OperatorAccess& access) const
    -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = access.san;
  actor.kind = cms::authz::ActorKind::peer_unix;
  actor.effective_caps = access.caps;
  actor.step_up_elevated = true;
  actor.service_name = "cmsctl";
  return actor;
}

auto AdminMtlsService::request_context(grpc::ServerContext* context) const
    -> MutationCallContext {
  MutationCallContext call;
  call.caller_service = "cmsctl";
  call.request_id = metadata_value(context, "x-request-id");
  if (call.request_id.empty()) {
    call.request_id = detail::generate_request_id();
  }
  call.traceparent = metadata_value(context, "traceparent");
  return call;
}

auto AdminMtlsService::record_audit(const cms::authz::ActorContext& actor,
                                    const OperatorAccess& access, std::string_view action,
                                    std::string_view target_kind, std::string_view target_id,
                                    std::string_view outcome, std::string_view metadata_json,
                                    const MutationCallContext& call) const -> Result<void> {
  if (handlers_.audit_ledger == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "audit_ledger unavailable"));
  }
  auto appended = handlers_.audit_ledger->append_entry(AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = access.san,
      .claimed_source_service = "cmsctl",
      .action = std::string{action},
      .target_kind = std::string{target_kind},
      .target_id = std::string{target_id},
      .outcome = std::string{outcome},
      .metadata_json = std::string{metadata_json},
      .request_id = call.request_id,
      .idempotency_key = call.idempotency_key,
  });
  if (!appended.has_value()) {
    return std::unexpected(appended.error());
  }
  return {};
}

grpc::Status AdminMtlsService::WhoAmI(grpc::ServerContext* context,
                                      const cms::v1::WhoAmIRequest* /*request*/,
                                      cms::v1::WhoAmIResponse* response) {
  auto access = resolve_operator(context, false);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  auto* peer = response->mutable_peer();
  peer->set_operator_san(access->san);
  peer->set_authorized(access->authorized);
  fill_caps(access->caps, peer->mutable_granted_caps());
  response->mutable_checked_at()->CopyFrom(now_timestamp());
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::PlanConfig(grpc::ServerContext* context,
                                          const cms::v1::PlanConfigRequest* request,
                                          cms::v1::PlanConfigResponse* response) {
  auto access = resolve_operator(context, true);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (handlers_.config_store == nullptr) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "config_store unavailable"));
  }
  auto actor = build_actor(*access);
  auto call = request_context(context);
  call.idempotency_key = std::string{request->idempotency_key()};
  auto plan = handlers_.config_store->plan_config(actor, request->desired_config_json(),
                                                  request->summary(), call);
  if (!plan.has_value()) {
    if (auto audited = record_audit(actor, *access, "config.plan", "config_plan", "none",
                                    "failed", "{}", call);
        !audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(plan.error());
  }
  if (auto audited = record_audit(actor, *access, "config.plan", "config_plan", plan->plan_id,
                                  "succeeded", "{}", call);
      !audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  response->set_plan_id(plan->plan_id);
  response->set_base_version(plan->base_version);
  for (const auto& diff : plan->diffs) {
    fill_diff(diff, response->add_diffs());
  }
  response->set_plan_digest_sha256(plan->plan_digest_sha256);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::DiffConfig(grpc::ServerContext* context,
                                          const cms::v1::DiffConfigRequest* request,
                                          cms::v1::DiffConfigResponse* response) {
  auto access = resolve_operator(context, false);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (handlers_.config_store == nullptr) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "config_store unavailable"));
  }
  auto diffs = handlers_.config_store->diff_versions(request->from_version(), request->to_version());
  if (!diffs.has_value()) {
    return cms::rpc::to_grpc_status(diffs.error());
  }
  for (const auto& diff : *diffs) {
    fill_diff(diff, response->add_diffs());
  }
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::ApplyConfig(grpc::ServerContext* context,
                                           const cms::v1::ApplyConfigRequest* request,
                                           cms::v1::ApplyConfigResponse* response) {
  auto access = resolve_operator(context, true);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (handlers_.config_store == nullptr) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "config_store unavailable"));
  }
  auto actor = build_actor(*access);
  auto call = request_context(context);
  call.idempotency_key = std::string{request->idempotency_key()};
  const std::string& plan_id = request->plan_id();
  auto applied = handlers_.config_store->apply_config(
      actor, plan_id, request->expected_plan_digest_sha256(), call);
  if (!applied.has_value()) {
    if (auto audited = record_audit(actor, *access, "config.apply", "config_plan",
                                    plan_id.empty() ? "none" : plan_id, "failed", "{}", call);
        !audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(applied.error());
  }
  if (auto audited = record_audit(actor, *access, "config.apply", "config_version",
                                  std::to_string(applied->active_version), "succeeded", "{}",
                                  call);
      !audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  auto applied_at = parse_postgres_timestamptz(applied->applied_at);
  if (!applied_at.has_value()) {
    return cms::rpc::to_grpc_status(applied_at.error());
  }
  response->set_active_version(applied->active_version);
  response->set_snapshot_digest_sha256(applied->snapshot_digest_sha256);
  response->mutable_applied_at()->CopyFrom(*applied_at);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::RollbackConfig(grpc::ServerContext* context,
                                              const cms::v1::RollbackConfigRequest* request,
                                              cms::v1::RollbackConfigResponse* response) {
  auto access = resolve_operator(context, true);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (handlers_.config_store == nullptr) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "config_store unavailable"));
  }
  auto actor = build_actor(*access);
  auto call = request_context(context);
  call.idempotency_key = std::string{request->idempotency_key()};
  auto rolled = handlers_.config_store->rollback_config(
      actor, request->target_version(), request->reason(), call);
  if (!rolled.has_value()) {
    if (auto audited = record_audit(actor, *access, "config.rollback", "config_version",
                                    std::to_string(request->target_version()), "failed", "{}",
                                    call);
        !audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(rolled.error());
  }
  if (auto audited = record_audit(actor, *access, "config.rollback", "config_version",
                                  std::to_string(rolled->active_version), "succeeded", "{}", call);
      !audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  auto applied_at = parse_postgres_timestamptz(rolled->applied_at);
  if (!applied_at.has_value()) {
    return cms::rpc::to_grpc_status(applied_at.error());
  }
  response->set_active_version(rolled->active_version);
  response->set_rolled_back_from_version(rolled->rolled_back_from_version);
  response->set_snapshot_digest_sha256(rolled->snapshot_digest_sha256);
  response->mutable_applied_at()->CopyFrom(*applied_at);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::RotateSealKey(grpc::ServerContext* context,
                                             const cms::v1::RotateSealKeyRequest* request,
                                             cms::v1::RotateSealKeyResponse* response) {
  auto access = resolve_operator(context, true);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (!handlers_.rotate_seal_key) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "rotate_seal_key handler unavailable"));
  }
  auto actor = build_actor(*access);
  auto call = request_context(context);
  call.idempotency_key = std::string{request->idempotency_key()};
  auto rotated = handlers_.rotate_seal_key(actor, request->new_master_key_id(),
                                           request->reason(), call);
  if (!rotated.has_value()) {
    if (auto audited = record_audit(actor, *access, "secret.rotate", "master_key",
                                    request->new_master_key_id().empty()
                                        ? "active"
                                        : request->new_master_key_id(),
                                    "failed", "{}", call);
        !audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(rotated.error());
  }
  if (auto audited = record_audit(
          actor, *access, "secret.rotate", "master_key", rotated->active_master_key_id,
          "succeeded",
          "{\"rewrapped\":" + std::to_string(rotated->rewrapped_secret_count) + "}", call);
      !audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  response->set_active_master_key_id(rotated->active_master_key_id);
  response->set_rewrapped_secret_count(rotated->rewrapped_secret_count);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::VerifyAuditChain(grpc::ServerContext* context,
                                                const cms::v1::VerifyAuditChainRequest* request,
                                                cms::v1::VerifyAuditChainResponse* response) {
  auto access = resolve_operator(context, false);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (handlers_.audit_ledger == nullptr) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "audit_ledger unavailable"));
  }
  auto verified = handlers_.audit_ledger->verify_chain(request->from_seq(), request->to_seq());
  if (!verified.has_value()) {
    return cms::rpc::to_grpc_status(verified.error());
  }
  response->set_valid(verified->valid);
  response->set_checked_count(verified->checked_count);
  response->set_broken_at_seq(verified->broken_at_seq);
  response->set_detail(verified->detail);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::CreateAuditCheckpoint(
    grpc::ServerContext* context, const cms::v1::CreateAuditCheckpointRequest* request,
    cms::v1::CreateAuditCheckpointResponse* response) {
  auto access = resolve_operator(context, true);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  if (!handlers_.create_checkpoint) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::unavailable, "create_checkpoint handler unavailable"));
  }
  auto actor = build_actor(*access);
  auto call = request_context(context);
  call.idempotency_key = std::string{request->idempotency_key()};
  auto cp = handlers_.create_checkpoint(actor, request->up_to_seq(), call);
  if (!cp.has_value()) {
    if (auto audited = record_audit(actor, *access, "audit.checkpoint", "audit_checkpoint",
                                    std::to_string(request->up_to_seq()), "failed", "{}", call);
        !audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(cp.error());
  }
  if (auto audited = record_audit(actor, *access, "audit.checkpoint", "audit_checkpoint",
                                  cp->checkpoint_id, "succeeded", "{}", call);
      !audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  auto created_at = parse_postgres_timestamptz(cp->created_at);
  if (!created_at.has_value()) {
    return cms::rpc::to_grpc_status(created_at.error());
  }
  response->set_checkpoint_id(cp->checkpoint_id);
  response->set_from_seq(cp->from_seq);
  response->set_to_seq(cp->to_seq);
  response->set_tip_hash_hex(cp->tip_hash_hex);
  response->set_ed25519_signature_base64(cp->ed25519_signature_base64);
  response->set_signing_key_id(cp->signing_key_id);
  response->mutable_created_at()->CopyFrom(*created_at);
  return grpc::Status::OK;
}

grpc::Status AdminMtlsService::GetServiceHealth(grpc::ServerContext* context,
                                                const cms::v1::GetServiceHealthRequest* /*request*/,
                                                cms::v1::GetServiceHealthResponse* response) {
  auto access = resolve_operator(context, false);
  if (!access) {
    return cms::rpc::to_grpc_status(access.error());
  }
  const auto checked_at = now_timestamp();
  std::vector<ServiceHealthEntry> entries;
  if (handlers_.health_provider) {
    entries = handlers_.health_provider();
  }
  if (entries.empty()) {
    entries.push_back(ServiceHealthEntry{
        .service_name = "control",
        .healthy = false,
        .detail = "health provider unavailable",
    });
  }
  for (const auto& entry : entries) {
    auto* out = response->add_services();
    out->set_service_name(entry.service_name);
    out->set_healthy(entry.healthy);
    out->set_detail(entry.detail);
    out->mutable_checked_at()->CopyFrom(checked_at);
  }
  return grpc::Status::OK;
}

}  // namespace cms::control
