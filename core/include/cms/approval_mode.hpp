#pragma once

#include <array>
#include <string_view>

namespace cms {

/// The values `tasks.approval_mode` accepts, in the order an operator reads them.
inline constexpr std::array<std::string_view, 3> k_approval_modes{"off", "learner", "all"};

/// @brief Whether a stored `tasks.approval_mode` value requires an administrator's approval (ADR 0073).
///
/// `off` and `learner` do not; `all` and any other stored value fail closed to requiring it.
[[nodiscard]] inline auto approval_mode_requires_approval(std::string_view mode) noexcept -> bool {
  return !(mode == "off" || mode == "learner");
}

}  // namespace cms
