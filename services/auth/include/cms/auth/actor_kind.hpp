#pragma once

#include <string_view>

#include <cms/authz/policy.hpp>

namespace cms::auth {

/// @brief Maps a stored principals.kind value to the wire actor kind auth emits.
///
/// `service` in the principals table is a human teacher account; machine callers are mTLS
/// identities with no principal row, so they never pass through this mapping.
[[nodiscard]] inline auto actor_kind_for_principal(std::string_view principal_kind) noexcept
    -> authz::ActorKind {
  if (principal_kind == "learner") {
    return authz::ActorKind::learner;
  }
  if (principal_kind == "admin") {
    return authz::ActorKind::admin;
  }
  if (principal_kind == "service" || principal_kind == "teacher") {
    return authz::ActorKind::teacher;
  }
  return authz::ActorKind::unspecified;
}

}  // namespace cms::auth
