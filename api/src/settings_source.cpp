#include <cms/api/settings_source.hpp>

#include <memory>

#include <cms/db/settings_loader.hpp>

namespace cms::api {

// The row-to-snapshot conversion lives once, in cms/db/settings_loader.hpp, because the judge reads the same rows
// before a run: two conversions would let the api and the judge disagree about what a malformed row means.

auto load_settings(db::connection& database) -> Result<std::shared_ptr<const SettingsSnapshot>> {
  return cms::db::load_settings(database);
}

}  // namespace cms::api
