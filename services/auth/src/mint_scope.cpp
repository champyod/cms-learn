#include "mint_scope.hpp"

#include <initializer_list>
#include <string>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

auto mask_of(std::initializer_list<std::string_view> names) -> authz::CapabilityMask {
  authz::CapabilityMask mask;
  for (const auto name : names) {
    auto parsed = authz::parse_capability(name);
    if (parsed) {
      mask.grant(*parsed);
    }
  }
  return mask;
}

auto is_subset_of(authz::CapabilityMask requested, authz::CapabilityMask ceiling) noexcept -> bool {
  return requested.intersect(ceiling) == requested;
}

auto deny_mint(std::string_view caller_san, std::string_view target, std::string_view reason)
    -> Result<void> {
  return std::unexpected(Error::make(
      ErrorCode::permission_denied,
      "MintServiceAssertion denied for caller " + std::string(caller_san) + " target " +
          std::string(target) + ": " + std::string(reason)));
}

auto is_service_subject(std::string_view subject_id, std::string_view service_name) noexcept -> bool {
  return subject_id == service_name ||
         subject_id == std::string("cms-") + std::string(service_name);
}

auto authorize_service_caller_mint(std::string_view caller_san, std::string_view target,
                                   std::string_view subject_id, authz::ActorKind actor_kind,
                                   authz::CapabilityMask caps) -> Result<void> {
  if (actor_kind != authz::ActorKind::service) {
    return deny_mint(caller_san, target, "a service caller may only mint service subjects");
  }
  if (caller_san == "cms-submission") {
    if (!is_service_subject(subject_id, "submission")) {
      return deny_mint(caller_san, target, "subject must be the submission service identity");
    }
    if (target == "bank") {
      return is_subset_of(caps, mask_of({"content:read"}))
                 ? Result<void>{}
                 : deny_mint(caller_san, target, "capability outside the allowed ceiling");
    }
    if (target == "classroom") {
      return is_subset_of(caps, mask_of({"classroom:read"}))
                 ? Result<void>{}
                 : deny_mint(caller_san, target, "capability outside the allowed ceiling");
    }
    return deny_mint(caller_san, target, "target is not allowed for this caller");
  }
  if (caller_san == "cms-classroom") {
    if (!is_service_subject(subject_id, "classroom")) {
      return deny_mint(caller_san, target, "subject must be the classroom service identity");
    }
    if (target == "submission") {
      return is_subset_of(caps, mask_of({"submission:read"}))
                 ? Result<void>{}
                 : deny_mint(caller_san, target, "capability outside the allowed ceiling");
    }
    return deny_mint(caller_san, target, "target is not allowed for this caller");
  }
  if (caller_san == "cms-control") {
    if (!is_service_subject(subject_id, "control")) {
      return deny_mint(caller_san, target, "subject must be the control service identity");
    }
    if (target != "auth") {
      return deny_mint(caller_san, target, "target is not allowed for this caller");
    }
    return caps.is_empty() ? Result<void>{}
                           : deny_mint(caller_san, target, "control may not mint capabilities");
  }
  if (caller_san == "cms-generator") {
    if (!is_service_subject(subject_id, "generator")) {
      return deny_mint(caller_san, target, "subject must be the generator service identity");
    }
    if (target == "bank") {
      return is_subset_of(caps, mask_of({"content:read", "content:write", "content:publish",
                                         "generation:write"}))
                 ? Result<void>{}
                 : deny_mint(caller_san, target, "capability outside the allowed ceiling");
    }
    if (target == "control") {
      return is_subset_of(caps, mask_of({"settings:read"}))
                 ? Result<void>{}
                 : deny_mint(caller_san, target, "capability outside the allowed ceiling");
    }
    return deny_mint(caller_san, target, "target is not allowed for this caller");
  }
  return deny_mint(caller_san, target, "caller has no mint scope");
}

auto authorize_gateway_mint(db::PgTransaction& tx, std::string_view target,
                            std::string_view subject_id, authz::ActorKind actor_kind,
                            authz::CapabilityMask caps) -> Result<void> {
  constexpr std::string_view caller = "cms-gateway";
  if (actor_kind == authz::ActorKind::service) {
    if (!is_service_subject(subject_id, "gateway")) {
      return deny_mint(caller, target, "gateway may only speak as service for its own identity");
    }
    return caps.is_empty() ? Result<void>{}
                           : deny_mint(caller, target, "gateway service identity carries no caps");
  }
  if (actor_kind != authz::ActorKind::learner && actor_kind != authz::ActorKind::admin &&
      actor_kind != authz::ActorKind::teacher) {
    return deny_mint(caller, target, "actor kind is not allowed for the gateway");
  }
  auto principal = detail::load_principal(tx, subject_id);
  if (!principal) {
    return deny_mint(caller, target, "subject is not a known principal");
  }
  if (principal->status != "active") {
    return deny_mint(caller, target, "subject principal is not active");
  }
  if (principal->kind != actor_kind) {
    return deny_mint(caller, target, "actor kind does not match the subject principal");
  }
  if (!is_subset_of(caps, principal->capabilities)) {
    return deny_mint(caller, target, "capabilities exceed the subject principal grants");
  }
  return {};
}

}  // namespace

auto authorize_assertion_mint(db::PgTransaction& tx, std::string_view caller_san,
                              std::string_view target_service, std::string_view subject_id,
                              authz::ActorKind actor_kind, authz::CapabilityMask caps)
    -> Result<void> {
  if (caller_san == "cms-gateway") {
    return authorize_gateway_mint(tx, target_service, subject_id, actor_kind, caps);
  }
  return authorize_service_caller_mint(caller_san, target_service, subject_id, actor_kind, caps);
}

}  // namespace cms::auth
