#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "cms/capability.hpp"

namespace cms {

/// @brief The role a member holds inside one classroom (ADR 0068).
enum class ClassroomRole : std::uint8_t {
  owner,
  teacher,
  learner,
};

inline constexpr std::size_t k_classroom_role_count = 3;

/// @brief A classroom role paired with the string the database spells it with.
struct ClassroomRoleName {
  ClassroomRole role;
  std::string_view name;

  friend constexpr bool operator==(const ClassroomRoleName&, const ClassroomRoleName&) = default;
};

/// @brief The role list, in the order the database enumeration declares.
inline constexpr std::array<ClassroomRoleName, k_classroom_role_count> k_classroom_role_names{{
    {ClassroomRole::owner, "owner"},
    {ClassroomRole::teacher, "teacher"},
    {ClassroomRole::learner, "learner"},
}};

/// @brief The registered name of a role.
/// @param role The value to spell.
/// @return The name, or an empty view when the value did not come from the enumeration.
[[nodiscard]] constexpr std::string_view classroom_role_name(ClassroomRole role) noexcept {
  for (const auto& entry : k_classroom_role_names) {
    if (entry.role == role) {
      return entry.name;
    }
  }
  return {};
}

/// @brief The inverse of classroom_role_name.
/// @param text The name as it was stored.
/// @return The role, or nothing when the text names no role.
[[nodiscard]] constexpr std::optional<ClassroomRole> classroom_role_from_text(std::string_view text) noexcept {
  for (const auto& entry : k_classroom_role_names) {
    if (entry.name == text) {
      return entry.role;
    }
  }
  return std::nullopt;
}

/// @brief The capabilities a role carries inside the classroom it holds it in.
/// @param role The member's role.
/// @return The set, empty for a learner, which is the point: a learner holds no authority over another.
[[nodiscard]] constexpr CapabilitySet classroom_role_capabilities(ClassroomRole role) noexcept {
  CapabilitySet set;
  switch (role) {
    case ClassroomRole::owner:
      set.grant(Capability::user_write);
      set.grant(Capability::user_approve);
      set.grant(Capability::submission_read);
      set.grant(Capability::content_read);
      set.grant(Capability::content_write);
      break;
    case ClassroomRole::teacher:
      set.grant(Capability::user_approve);
      set.grant(Capability::submission_read);
      set.grant(Capability::content_read);
      break;
    case ClassroomRole::learner:
      break;
  }
  return set;
}

}  // namespace cms
