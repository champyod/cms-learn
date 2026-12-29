#include <cms/authz/policy.hpp>

#include <algorithm>
#include <span>
#include <string>
#include <string_view>

namespace cms::authz {
namespace {

auto contains_id(std::span<const std::string> list, std::string_view target) noexcept -> bool {
  if (target.empty()) {
    return false;
  }
  return std::find(list.begin(), list.end(), target) != list.end();
}

auto shares_any_id(std::span<const std::string> left,
                   std::span<const std::string> right) noexcept -> bool {
  for (const auto& id : left) {
    if (contains_id(right, id)) {
      return true;
    }
  }
  return false;
}

auto is_org_admin(const ActorContext& actor, std::string_view organization_id) noexcept -> bool {
  if (actor.kind != ActorKind::admin || organization_id.empty()) {
    return false;
  }
  return contains_id(actor.org_memberships, organization_id);
}

}  // namespace

auto capability_to_string(Capability capability) noexcept -> std::string_view {
  for (const auto& entry : CAPABILITY_TABLE) {
    if (entry.capability == capability) {
      return entry.name;
    }
  }
  return {};
}

auto parse_capability(std::string_view name) -> Result<Capability> {
  for (const auto& entry : CAPABILITY_TABLE) {
    if (entry.name == name) {
      return entry.capability;
    }
  }
  return std::unexpected(
      Error::make(ErrorCode::permission_denied, "unknown capability: " + std::string{name}));
}

auto parse_capability_mask(std::span<const std::string> names) -> Result<CapabilityMask> {
  CapabilityMask mask;
  for (const auto& name : names) {
    const auto parsed = parse_capability(name);
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    mask.grant(*parsed);
  }
  return mask;
}

auto effective_capabilities(CapabilityMask principal_caps, CapabilityMask token_scopes) noexcept
    -> CapabilityMask {
  return principal_caps & token_scopes;
}

auto actor_kind_to_string(ActorKind kind) noexcept -> std::string_view {
  switch (kind) {
    case ActorKind::learner:
      return "learner";
    case ActorKind::admin:
      return "admin";
    case ActorKind::service:
      return "service";
    case ActorKind::peer_unix:
      return "peer_unix";
    case ActorKind::teacher:
      return "teacher";
    case ActorKind::unspecified:
      return {};
  }
  return {};
}

auto parse_actor_kind(std::string_view name) -> Result<ActorKind> {
  if (name == "learner") {
    return ActorKind::learner;
  }
  if (name == "admin") {
    return ActorKind::admin;
  }
  if (name == "service") {
    return ActorKind::service;
  }
  if (name == "peer_unix") {
    return ActorKind::peer_unix;
  }
  if (name == "teacher") {
    return ActorKind::teacher;
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "unknown actor_kind: " + std::string{name}));
}

auto can_access_task(const ActorContext& actor, const TaskResource& task,
                     bool require_write) noexcept -> bool {
  if (actor.kind == ActorKind::unspecified || actor.principal_id.empty()) {
    return false;
  }
  if (require_write) {
    if (!actor.effective_caps.has(Capability::content_write)) {
      return false;
    }
    if (actor.kind == ActorKind::service) {
      return true;
    }
    if (is_org_admin(actor, task.organization_id)) {
      return true;
    }
    return !task.owner_id.empty() && task.owner_id == actor.principal_id;
  }

  if (!actor.effective_caps.has(Capability::content_read)) {
    return false;
  }
  if (actor.kind == ActorKind::service) {
    return true;
  }
  if (is_org_admin(actor, task.organization_id)) {
    return true;
  }
  if (!task.owner_id.empty() && task.owner_id == actor.principal_id) {
    return true;
  }
  if (task.is_published) {
    return task.organization_id.empty() ||
           contains_id(actor.org_memberships, task.organization_id);
  }
  return shares_any_id(actor.classroom_memberships, task.classroom_ids) ||
         shares_any_id(actor.managed_classrooms, task.classroom_ids);
}

auto can_access_classroom(const ActorContext& actor, const ClassroomResource& classroom) noexcept
    -> bool {
  if (actor.kind == ActorKind::unspecified || actor.principal_id.empty() ||
      classroom.classroom_id.empty()) {
    return false;
  }
  if (classroom.requires_manage) {
    if (!actor.effective_caps.has(Capability::classroom_manage)) {
      return false;
    }
    return is_org_admin(actor, classroom.organization_id) ||
           contains_id(actor.managed_classrooms, classroom.classroom_id);
  }

  if (!actor.effective_caps.has(Capability::classroom_read)) {
    return false;
  }
  if (actor.kind == ActorKind::service) {
    return true;
  }
  return is_org_admin(actor, classroom.organization_id) ||
         contains_id(actor.managed_classrooms, classroom.classroom_id) ||
         contains_id(actor.classroom_memberships, classroom.classroom_id);
}

auto can_perform_privileged_control(const ActorContext& actor, Capability required) noexcept
    -> bool {
  if (actor.principal_id.empty() || !actor.effective_caps.has(required)) {
    return false;
  }
  if (actor.kind == ActorKind::peer_unix) {
    return true;
  }
  if (actor.kind == ActorKind::admin) {
    return actor.step_up_elevated;
  }
  return false;
}

auto can_certify_task(const ActorContext& actor) noexcept -> bool {
  if (actor.kind != ActorKind::service || actor.principal_id.empty()) {
    return false;
  }
  if (actor.service_name == "judge") {
    return actor.effective_caps.has(Capability::content_publish);
  }
  if (actor.service_name == "generator") {
    return actor.effective_caps.has(Capability::generation_write);
  }
  return false;
}

}  // namespace cms::authz
