#pragma once

#include <optional>
#include <string_view>

#include <cms/api/actor.hpp>
#include <cms/capability.hpp>
#include <cms/classroom.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>

namespace cms::api {

/// @brief The role the actor holds in the classroom, when it holds one.
/// @param database The connection; the caller owns the transaction.
/// @param member_kind The account kind the actor came from.
/// @param member_id The actor's id.
/// @param classroom_id The classroom the action names.
/// @return The role, nothing when the actor is no member, or an error when the read fails.
[[nodiscard]] Result<std::optional<ClassroomRole>> classroom_role_of(db::connection& database,
                                                                    std::string_view member_kind,
                                                                    std::string_view member_id,
                                                                    std::string_view classroom_id);

/// @brief Whether the actor may exercise a capability inside this classroom (ADR 0068).
///
/// A capability is held either site-wide or through the actor's role in the classroom the action names,
/// and nothing else counts: an action that names no classroom never reaches this check.
[[nodiscard]] Result<void> authorize_in_classroom(db::connection& database, const Actor& actor,
                                                  std::string_view classroom_id, Capability capability);

}  // namespace cms::api
