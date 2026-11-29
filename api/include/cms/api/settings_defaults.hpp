#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/settings_defaults.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

// The declared defaults are one list shared with the judge (cms/settings_defaults.hpp), so an unset site
// means the same thing to both programs; these names are re-exported here because every reader of them is
// in this namespace.
using cms::SettingDefault;
using cms::k_setting_defaults;

/// @brief Reads a boolean setting, falling back to the declared default.
[[nodiscard]] bool setting_bool(const SettingsSnapshot& snapshot, std::string_view key);

/// @brief Reads a text setting, falling back to the declared default.
[[nodiscard]] std::string setting_text(const SettingsSnapshot& snapshot, std::string_view key);

/// @brief Reads an integer setting, falling back to the declared default.
[[nodiscard]] std::int64_t setting_int(const SettingsSnapshot& snapshot, std::string_view key);

}  // namespace cms::api
