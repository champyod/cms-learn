#pragma once

#include <cms/settings_read.hpp>
#include <cms/settings_snapshot.hpp>

#include <string>
#include <string_view>

namespace cms::api {

/// @brief Whether the feature named @p name is switched on for this site.
///
/// A feature is a setting, not a compiled-in choice: the key is `features.<name>`, its default is what the catalogue
/// declares, and an operator turns it off without a redeploy. A surface that has no route yet has no reader here,
/// which is why `tools/check-settings.sh` still reports it as unread rather than pretending it is wired.
[[nodiscard]] inline auto feature_enabled(const SettingsSnapshot& snapshot, std::string_view name) -> bool {
  return setting_flag(snapshot, "features." + std::string{name});
}

}  // namespace cms::api
