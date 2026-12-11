#include <cms/api/settings_defaults.hpp>

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/settings_read.hpp>

namespace cms::api {

// The read-and-fall-back rule lives once, in cms/settings_read.hpp. These three names stay because every reader
// of a setting in this service is in this namespace and a call site should not have to know which header owns the
// rule; they delegate, so a row that is absent and a kind that does not match answer the same way here as in the
// judge.

auto setting_bool(const SettingsSnapshot& snapshot, std::string_view key) -> bool {
  return cms::setting_flag(snapshot, key);
}

auto setting_text(const SettingsSnapshot& snapshot, std::string_view key) -> std::string {
  return cms::setting_text(snapshot, key);
}

auto setting_int(const SettingsSnapshot& snapshot, std::string_view key) -> std::int64_t {
  return cms::setting_number(snapshot, key);
}

}  // namespace cms::api
