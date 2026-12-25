#include "grpc_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

#include <cms/rpc/status.hpp>

#include "time_util.hpp"

namespace cms::control {
namespace {

using cms::rpc::VerifiedCall;

constexpr std::array<std::string_view, 3> APPEND_AUDIT_ALLOWED_CALLERS{"gateway", "control",
                                                                        "generator"};

[[nodiscard]] auto trim_ascii(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

[[nodiscard]] auto caller_service_of(const VerifiedCall& call) -> std::string {
  if (!call.caller_service.empty()) {
    return call.caller_service;
  }
  return call.peer_san;
}

[[nodiscard]] auto to_proto_actor_kind(cms::authz::ActorKind kind) noexcept -> cms::v1::ActorKind {
  switch (kind) {
    case cms::authz::ActorKind::learner:
      return cms::v1::ACTOR_KIND_LEARNER;
    case cms::authz::ActorKind::admin:
      return cms::v1::ACTOR_KIND_ADMIN;
    case cms::authz::ActorKind::service:
      return cms::v1::ACTOR_KIND_SERVICE;
    case cms::authz::ActorKind::peer_unix:
      return cms::v1::ACTOR_KIND_PEER_UNIX;
    case cms::authz::ActorKind::teacher:
      return cms::v1::ACTOR_KIND_TEACHER;
    case cms::authz::ActorKind::unspecified:
      return cms::v1::ACTOR_KIND_UNSPECIFIED;
  }
  return cms::v1::ACTOR_KIND_UNSPECIFIED;
}

[[nodiscard]] auto from_proto_actor_kind(cms::v1::ActorKind kind)
    -> Result<cms::authz::ActorKind> {
  switch (kind) {
    case cms::v1::ACTOR_KIND_LEARNER:
      return cms::authz::ActorKind::learner;
    case cms::v1::ACTOR_KIND_ADMIN:
      return cms::authz::ActorKind::admin;
    case cms::v1::ACTOR_KIND_SERVICE:
      return cms::authz::ActorKind::service;
    case cms::v1::ACTOR_KIND_TEACHER:
      return cms::authz::ActorKind::teacher;
    case cms::v1::ACTOR_KIND_UNSPECIFIED:
    case cms::v1::ACTOR_KIND_PEER_UNIX:
    default:
      break;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid actor kind"));
}

[[nodiscard]] auto to_proto_audit_outcome(std::string_view outcome) noexcept
    -> cms::v1::AuditOutcome {
  if (outcome == "allowed") {
    return cms::v1::AUDIT_OUTCOME_ALLOWED;
  }
  if (outcome == "denied") {
    return cms::v1::AUDIT_OUTCOME_DENIED;
  }
  if (outcome == "succeeded") {
    return cms::v1::AUDIT_OUTCOME_SUCCEEDED;
  }
  if (outcome == "failed") {
    return cms::v1::AUDIT_OUTCOME_FAILED;
  }
  return cms::v1::AUDIT_OUTCOME_UNSPECIFIED;
}

[[nodiscard]] auto from_proto_audit_outcome(cms::v1::AuditOutcome outcome)
    -> Result<std::string> {
  switch (outcome) {
    case cms::v1::AUDIT_OUTCOME_ALLOWED:
      return std::string{"allowed"};
    case cms::v1::AUDIT_OUTCOME_DENIED:
      return std::string{"denied"};
    case cms::v1::AUDIT_OUTCOME_SUCCEEDED:
      return std::string{"succeeded"};
    case cms::v1::AUDIT_OUTCOME_FAILED:
      return std::string{"failed"};
    case cms::v1::AUDIT_OUTCOME_UNSPECIFIED:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "audit outcome must be specified"));
    default:
      break;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid audit outcome"));
}

[[nodiscard]] auto to_proto_tier(SettingTier tier) noexcept -> cms::v1::SettingTier {
  switch (tier) {
    case SettingTier::operator_tier:
      return cms::v1::SETTING_TIER_OPERATOR;
    case SettingTier::security:
      return cms::v1::SETTING_TIER_SECURITY;
    case SettingTier::runtime:
      return cms::v1::SETTING_TIER_RUNTIME;
  }
  return cms::v1::SETTING_TIER_UNSPECIFIED;
}

void fill_diff_entry(const ConfigDiffEntry& diff, cms::v1::ConfigDiffEntry* out) {
  out->set_key(diff.key);
  out->set_old_value_json(diff.old_value_json);
  out->set_new_value_json(diff.new_value_json);
  out->set_requires_restart(diff.requires_restart);
}

[[nodiscard]] auto require_audit_read(const cms::authz::ActorContext& actor) -> Result<void> {
  if (actor.kind == cms::authz::ActorKind::peer_unix ||
      actor.effective_caps.has(cms::authz::Capability::audit_read)) {
    return {};
  }
  return std::unexpected(Error::make(
        ErrorCode::permission_denied, "audit:read capability is required for this RPC"));
}

[[nodiscard]] auto require_settings_write(const cms::authz::ActorContext& actor) -> Result<void> {
  if (!cms::authz::can_perform_privileged_control(actor,
                                                  cms::authz::Capability::settings_write)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "settings:write with peer_unix or step_up_elevated admin is required"));
  }
  return {};
}

[[nodiscard]] auto require_secret_write(const cms::authz::ActorContext& actor) -> Result<void> {
  if (!cms::authz::can_perform_privileged_control(
          actor, cms::authz::Capability::settings_secret_write)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "settings:secret_write with peer_unix or step_up_elevated admin is required"));
  }
  return {};
}

[[nodiscard]] auto require_snapshot_read(const cms::authz::ActorContext& actor) -> Result<void> {
  if (actor.kind == cms::authz::ActorKind::service) {
    return {};
  }
  if (actor.kind == cms::authz::ActorKind::admin &&
      actor.effective_caps.has(cms::authz::Capability::settings_read)) {
    return {};
  }
  return std::unexpected(Error::make(
      ErrorCode::permission_denied,
      "GetActiveSnapshot requires an authenticated service actor or admin with settings:read"));
}

[[nodiscard]] auto verified_call_or_error() -> Result<VerifiedCall> {
  return cms::rpc::require_current_call();
}

[[nodiscard]] auto is_append_audit_caller(const VerifiedCall& call) -> bool {
  const std::string caller = caller_service_of(call);
  return std::find(APPEND_AUDIT_ALLOWED_CALLERS.begin(), APPEND_AUDIT_ALLOWED_CALLERS.end(),
                   caller) != APPEND_AUDIT_ALLOWED_CALLERS.end();
}

}  // namespace

ControlServiceImpl::ControlServiceImpl(
    ConfigStore& config_store, SecretStore& secret_store, AuditLedger& audit_ledger,
    const cms::crypto::MasterKeyRing& seal_ring,
    const cms::crypto::Ed25519Keypair& checkpoint_keypair, std::string checkpoint_key_id,
    std::function<std::vector<ServiceHealthEntry>()> health_provider)
    : config_store_(config_store),
      secret_store_(secret_store),
      audit_ledger_(audit_ledger),
      seal_ring_(seal_ring),
      checkpoint_keypair_(checkpoint_keypair),
      checkpoint_key_id_(std::move(checkpoint_key_id)),
      health_provider_(std::move(health_provider)) {}

auto ControlServiceImpl::resolve_actor(const VerifiedCall& call) const
    -> Result<cms::authz::ActorContext> {
  if (call.claims.sub.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "verified assertion subject is empty"));
  }
  auto kind = cms::authz::parse_actor_kind(call.claims.actor_kind);
  if (!kind.has_value()) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "verified assertion has an invalid actor_kind"));
  }
  if (*kind == cms::authz::ActorKind::peer_unix) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "peer_unix actors are only accepted over the local UDS"));
  }
  auto caps = cms::authz::parse_capability_mask(call.claims.caps);
  if (!caps.has_value()) {
    return std::unexpected(caps.error());
  }
  cms::authz::ActorContext actor;
  actor.principal_id = call.claims.sub;
  actor.kind = *kind;
  actor.effective_caps = *caps;
  // The assertion carries the authoritative scoped capability set; gateway only grants write
  // capabilities to elevated admin sessions, so an admin assertion is treated as step-up elevated.
  actor.step_up_elevated = (actor.kind == cms::authz::ActorKind::admin);
  actor.service_name = call.caller_service;
  return actor;
}

auto ControlServiceImpl::record_audit(const cms::authz::ActorContext& actor,
                                      const VerifiedCall& call, std::string_view action,
                                      std::string_view target_kind, std::string_view target_id,
                                      std::string_view outcome, std::string_view metadata_json)
    -> Result<void> {
  AppendAuditInput input{
      .actor = actor,
      .verified_mtls_peer_san = call.peer_san,
      .claimed_source_service = "",
      .action = std::string{action},
      .target_kind = std::string{target_kind},
      .target_id = std::string{target_id},
      .outcome = std::string{outcome},
      .metadata_json = std::string{metadata_json},
      .request_id = call.request_id,
      .idempotency_key = "",
  };
  auto appended = audit_ledger_.append_entry(input);
  if (!appended.has_value()) {
    return std::unexpected(appended.error());
  }
  return {};
}

grpc::Status ControlServiceImpl::PlanConfig(grpc::ServerContext* /*context*/,
                                            const cms::v1::PlanConfigRequest* request,
                                            cms::v1::PlanConfigResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_settings_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (trim_ascii(request->summary()).empty()) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "summary must be non-empty"));
  }
  auto validated = validate_config_snapshot(request->desired_config_json());
  if (!validated.has_value()) {
    response->add_validation_errors(validated.error().message);
    auto active = config_store_.get_active_snapshot();
    if (active.has_value()) {
      response->set_base_version(active->version);
    }
    auto audited = record_audit(*actor, *call, "config.plan", "config_plan", "invalid", "failed",
                                R"({"validation":"rejected"})");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return grpc::Status::OK;
  }
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  auto plan = config_store_.plan_config(*actor, request->desired_config_json(), request->summary(),
                                        call_ctx);
  if (!plan.has_value()) {
    auto audited = record_audit(*actor, *call, "config.plan", "config_plan", "none", "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(plan.error());
  }
  auto audited = record_audit(*actor, *call, "config.plan", "config_plan", plan->plan_id,
                              "succeeded", "{}");
  if (!audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  response->set_plan_id(plan->plan_id);
  response->set_base_version(plan->base_version);
  for (const auto& diff : plan->diffs) {
    fill_diff_entry(diff, response->add_diffs());
  }
  response->set_plan_digest_sha256(plan->plan_digest_sha256);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::DiffConfig(grpc::ServerContext* /*context*/,
                                            const cms::v1::DiffConfigRequest* request,
                                            cms::v1::DiffConfigResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_settings_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  auto diffs = config_store_.diff_versions(request->from_version(), request->to_version());
  if (!diffs.has_value()) {
    return cms::rpc::to_grpc_status(diffs.error());
  }
  for (const auto& diff : *diffs) {
    fill_diff_entry(diff, response->add_diffs());
  }
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::ApplyConfig(grpc::ServerContext* /*context*/,
                                             const cms::v1::ApplyConfigRequest* request,
                                             cms::v1::ApplyConfigResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_settings_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  auto applied =
      config_store_.apply_config(*actor, request->plan_id(), request->expected_plan_digest_sha256(),
                                 call_ctx);
  if (!applied.has_value()) {
    auto audited = record_audit(*actor, *call, "config.apply", "config_plan",
                                request->plan_id().empty() ? "none" : request->plan_id(), "failed",
                                "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(applied.error());
  }
  auto audited = record_audit(*actor, *call, "config.apply", "config_version",
                              std::to_string(applied->active_version), "succeeded", "{}");
  if (!audited) {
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

grpc::Status ControlServiceImpl::RollbackConfig(grpc::ServerContext* /*context*/,
                                                const cms::v1::RollbackConfigRequest* request,
                                                cms::v1::RollbackConfigResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_settings_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  auto rolled =
      config_store_.rollback_config(*actor, request->target_version(), request->reason(), call_ctx);
  if (!rolled.has_value()) {
    auto audited = record_audit(*actor, *call, "config.rollback", "config_version",
                                std::to_string(request->target_version()), "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(rolled.error());
  }
  auto audited = record_audit(*actor, *call, "config.rollback", "config_version",
                              std::to_string(rolled->active_version), "succeeded", "{}");
  if (!audited) {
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

grpc::Status ControlServiceImpl::GetActiveSnapshot(grpc::ServerContext* /*context*/,
                                                   const cms::v1::GetActiveSnapshotRequest* request,
                                                   cms::v1::GetActiveSnapshotResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_snapshot_read(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  auto snapshot = config_store_.get_active_snapshot();
  if (!snapshot.has_value()) {
    if (snapshot.error().code != ErrorCode::not_found) {
      return cms::rpc::to_grpc_status(snapshot.error());
    }
    response->set_active_version(0);
    response->set_unchanged(request->known_version() == 0);
    return grpc::Status::OK;
  }
  response->set_active_version(snapshot->version);
  response->set_snapshot_digest_sha256(snapshot->snapshot_digest_sha256);
  auto applied_at = parse_postgres_timestamptz(snapshot->applied_at);
  if (!applied_at.has_value()) {
    return cms::rpc::to_grpc_status(applied_at.error());
  }
  response->mutable_applied_at()->CopyFrom(*applied_at);
  const bool unchanged =
      request->known_version() > 0 && request->known_version() == snapshot->version;
  response->set_unchanged(unchanged);
  if (unchanged) {
    return grpc::Status::OK;
  }
  auto settings = expand_snapshot_settings(snapshot->snapshot_json);
  if (!settings.has_value()) {
    return cms::rpc::to_grpc_status(settings.error());
  }
  for (const auto& setting : *settings) {
    auto* out = response->add_settings();
    out->set_key(setting.key);
    out->set_value_json(setting.value_json);
    out->set_tier(to_proto_tier(setting.tier));
    out->set_hot_reloadable(setting.hot_reloadable);
  }
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::PutSealedSecret(grpc::ServerContext* /*context*/,
                                                 const cms::v1::PutSealedSecretRequest* request,
                                                 cms::v1::PutSealedSecretResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_secret_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  const std::string_view plaintext{request->plaintext_value().data(),
                                   request->plaintext_value().size()};
  auto stored = secret_store_.put_secret(*actor, request->secret_key(), plaintext,
                                         request->reason(), call_ctx);
  if (!stored.has_value()) {
    auto audited = record_audit(*actor, *call, "secret.put", "sealed_secret",
                                request->secret_key().empty() ? "none" : request->secret_key(),
                                "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(stored.error());
  }
  auto audited = record_audit(*actor, *call, "secret.put", "sealed_secret", stored->secret_key,
                              "succeeded", "{}");
  if (!audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  auto updated_at = parse_postgres_timestamptz(stored->updated_at);
  if (!updated_at.has_value()) {
    return cms::rpc::to_grpc_status(updated_at.error());
  }
  response->set_secret_key(stored->secret_key);
  response->set_key_version(stored->key_version);
  response->set_master_key_id(stored->master_key_id);
  response->mutable_updated_at()->CopyFrom(*updated_at);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::RotateSealKey(grpc::ServerContext* /*context*/,
                                               const cms::v1::RotateSealKeyRequest* request,
                                               cms::v1::RotateSealKeyResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_secret_write(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const std::string& new_key_id = request->new_master_key_id();
  if (!new_key_id.empty() && new_key_id != seal_ring_.primary_id()) {
    auto audited = record_audit(*actor, *call, "secret.rotate", "master_key",
                                new_key_id.empty() ? "active" : new_key_id, "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::invalid_argument,
        "new_master_key_id must match the loaded primary seal key identifier"));
  }
  const std::string reason = trim_ascii(request->reason()).empty()
                                 ? std::string{"seal key rotation"}
                                 : std::string{request->reason()};
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  auto rotated = secret_store_.rotate_seal_key(*actor, seal_ring_, reason, call_ctx);
  if (!rotated.has_value()) {
    auto audited = record_audit(*actor, *call, "secret.rotate", "master_key",
                                new_key_id.empty() ? "active" : new_key_id, "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(rotated.error());
  }
  auto audited = record_audit(
      *actor, *call, "secret.rotate", "master_key", rotated->active_master_key_id, "succeeded",
      "{\"rewrapped\":" + std::to_string(rotated->rewrapped_secret_count) + "}");
  if (!audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  response->set_active_master_key_id(rotated->active_master_key_id);
  response->set_rewrapped_secret_count(rotated->rewrapped_secret_count);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::AppendAuditEntry(grpc::ServerContext* /*context*/,
                                                  const cms::v1::AppendAuditEntryRequest* request,
                                                  cms::v1::AppendAuditEntryResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!is_append_audit_caller(*call)) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied,
        "AppendAuditEntry is restricted to allowlisted service callers"));
  }
  auto verified_actor = resolve_actor(*call);
  if (!verified_actor) {
    return cms::rpc::to_grpc_status(verified_actor.error());
  }
  auto kind = from_proto_actor_kind(request->actor().kind());
  if (!kind.has_value()) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied,
        "AppendAuditEntry requires an actor kind of learner, admin, teacher, or service"));
  }
  if (request->actor().id().empty()) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "actor.id must be non-empty"));
  }
  if (*kind != verified_actor->kind || request->actor().id() != verified_actor->principal_id) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied,
        "AppendAuditEntry actor must match the verified assertion identity"));
  }
  auto outcome = from_proto_audit_outcome(request->outcome());
  if (!outcome.has_value()) {
    return cms::rpc::to_grpc_status(outcome.error());
  }
  cms::authz::ActorContext actor = *verified_actor;
  actor.step_up_elevated = request->actor().step_up_elevated();
  actor.service_name = call->caller_service;
  const std::string request_id =
      request->request_id().empty() ? call->request_id : request->request_id();
  AppendAuditInput input{
      .actor = actor,
      .verified_mtls_peer_san = call->peer_san,
      .claimed_source_service = request->source_service(),
      .action = request->action(),
      .target_kind = request->target_kind(),
      .target_id = request->target_id(),
      .outcome = *outcome,
      .metadata_json = request->metadata_json(),
      .request_id = request_id,
      .idempotency_key = request->idempotency_key(),
  };
  auto appended = audit_ledger_.append_entry(input);
  if (!appended.has_value()) {
    return cms::rpc::to_grpc_status(appended.error());
  }
  auto recorded_at = parse_postgres_timestamptz(appended->recorded_at);
  if (!recorded_at.has_value()) {
    return cms::rpc::to_grpc_status(recorded_at.error());
  }
  response->set_seq(appended->seq);
  response->set_entry_hash_hex(appended->entry_hash_hex);
  response->set_prev_hash_hex(appended->prev_hash_hex);
  response->mutable_recorded_at()->CopyFrom(*recorded_at);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::ListAuditEntries(grpc::ServerContext* /*context*/,
                                                  const cms::v1::ListAuditEntriesRequest* request,
                                                  cms::v1::ListAuditEntriesResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_audit_read(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  AuditListFilter filter;
  if (request->has_from_time()) {
    auto from_micros = timestamp_to_unix_micros(request->from_time());
    if (!from_micros.has_value()) {
      return cms::rpc::to_grpc_status(from_micros.error());
    }
    filter.from_unix_micros = *from_micros;
  }
  if (request->has_to_time()) {
    auto to_micros = timestamp_to_unix_micros(request->to_time());
    if (!to_micros.has_value()) {
      return cms::rpc::to_grpc_status(to_micros.error());
    }
    filter.to_unix_micros = *to_micros;
  }
  filter.actor_id = request->actor_id();
  filter.action = request->action();
  filter.source_service = request->source_service();
  if (request->outcome() != cms::v1::AUDIT_OUTCOME_UNSPECIFIED) {
    auto outcome = from_proto_audit_outcome(request->outcome());
    if (!outcome.has_value()) {
      return cms::rpc::to_grpc_status(outcome.error());
    }
    filter.outcome = *outcome;
  }
  filter.page_size = request->page().page_size();
  filter.page_token = request->page().page_token();
  auto page = audit_ledger_.list_entries(filter);
  if (!page.has_value()) {
    return cms::rpc::to_grpc_status(page.error());
  }
  for (const auto& entry : page->entries) {
    auto* out = response->add_entries();
    out->set_seq(entry.seq);
    out->set_source_service(entry.source_service);
    auto kind = cms::authz::parse_actor_kind(entry.actor_kind);
    if (!kind.has_value()) {
      return cms::rpc::to_grpc_status(Error::make(
          ErrorCode::internal, "stored audit entry has an invalid actor_kind"));
    }
    auto* out_actor = out->mutable_actor();
    out_actor->set_kind(to_proto_actor_kind(*kind));
    out_actor->set_id(entry.actor_id);
    out->set_action(entry.action);
    out->set_target_kind(entry.target_kind);
    out->set_target_id(entry.target_id);
    out->set_outcome(to_proto_audit_outcome(entry.outcome));
    out->set_metadata_json(entry.metadata_json);
    out->set_prev_hash_hex(entry.prev_hash_hex);
    out->set_entry_hash_hex(entry.entry_hash_hex);
    auto recorded_at = parse_postgres_timestamptz(entry.recorded_at);
    if (!recorded_at.has_value()) {
      return cms::rpc::to_grpc_status(recorded_at.error());
    }
    out->mutable_recorded_at()->CopyFrom(*recorded_at);
  }
  response->mutable_page_info()->set_next_page_token(page->next_page_token);
  response->mutable_page_info()->set_has_more(page->has_more);
  response->set_total(page->total);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::VerifyAuditChain(grpc::ServerContext* /*context*/,
                                                  const cms::v1::VerifyAuditChainRequest* request,
                                                  cms::v1::VerifyAuditChainResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  if (auto allowed = require_audit_read(*actor); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  auto verified = audit_ledger_.verify_chain(request->from_seq(), request->to_seq());
  if (!verified.has_value()) {
    return cms::rpc::to_grpc_status(verified.error());
  }
  response->set_valid(verified->valid);
  response->set_checked_count(verified->checked_count);
  response->set_broken_at_seq(verified->broken_at_seq);
  response->set_detail(verified->detail);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::CreateAuditCheckpoint(
    grpc::ServerContext* /*context*/, const cms::v1::CreateAuditCheckpointRequest* request,
    cms::v1::CreateAuditCheckpointResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto actor = resolve_actor(*call);
  if (!actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  const cms::control::MutationCallContext call_ctx{
      .caller_service = caller_service_of(*call),
      .idempotency_key = request->idempotency_key(),
      .request_id = call->request_id,
      .traceparent = call->traceparent,
  };
  auto checkpoint = audit_ledger_.create_checkpoint(*actor, checkpoint_keypair_,
                                                    checkpoint_key_id_, request->up_to_seq(),
                                                    call_ctx);
  if (!checkpoint.has_value()) {
    auto audited = record_audit(*actor, *call, "audit.checkpoint", "audit_checkpoint",
                                std::to_string(request->up_to_seq()), "failed", "{}");
    if (!audited) {
      return cms::rpc::to_grpc_status(audited.error());
    }
    return cms::rpc::to_grpc_status(checkpoint.error());
  }
  auto audited = record_audit(*actor, *call, "audit.checkpoint", "audit_checkpoint",
                              checkpoint->checkpoint_id, "succeeded", "{}");
  if (!audited) {
    return cms::rpc::to_grpc_status(audited.error());
  }
  auto created_at = parse_postgres_timestamptz(checkpoint->created_at);
  if (!created_at.has_value()) {
    return cms::rpc::to_grpc_status(created_at.error());
  }
  response->set_checkpoint_id(checkpoint->checkpoint_id);
  response->set_from_seq(checkpoint->from_seq);
  response->set_to_seq(checkpoint->to_seq);
  response->set_tip_hash_hex(checkpoint->tip_hash_hex);
  response->set_ed25519_signature_base64(checkpoint->ed25519_signature_base64);
  response->set_signing_key_id(checkpoint->signing_key_id);
  response->mutable_created_at()->CopyFrom(*created_at);
  return grpc::Status::OK;
}

grpc::Status ControlServiceImpl::GetServiceHealth(grpc::ServerContext* /*context*/,
                                                  const cms::v1::GetServiceHealthRequest* /*request*/,
                                                  cms::v1::GetServiceHealthResponse* response) {
  auto call = verified_call_or_error();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (auto actor = resolve_actor(*call); !actor) {
    return cms::rpc::to_grpc_status(actor.error());
  }
  const auto checked_at = now_timestamp();
  std::vector<ServiceHealthEntry> entries;
  if (health_provider_) {
    entries = health_provider_();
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
