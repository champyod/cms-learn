#pragma once

#include <cms/approval_mode.hpp>
#include <cms/settings_read.hpp>
#include <cms/settings_snapshot.hpp>

#include <string_view>

namespace cms::api {

/// @brief Whether a generated task needs an administrator's approval before publishing under @p snapshot.
///
/// `tasks.approval_mode` is `off` (no approval), `learner` (only learner-requested tasks; that path is not built,
/// so no task qualifies) or `all`. Any other stored value fails closed to requiring approval (ADR 0073).
[[nodiscard]] inline auto generated_task_needs_approval(const SettingsSnapshot& snapshot) -> bool {
  return cms::approval_mode_requires_approval(setting_text_of(snapshot, "tasks.approval_mode"));
}

}  // namespace cms::api
