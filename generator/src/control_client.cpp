#include <cms/generate/control_client.hpp>

#include <utility>

namespace cms::generate {

void MemoryControlClient::set_setting(std::string key, std::string value_json, std::int32_t tier,
                                      bool hot_reloadable) {
  for (auto& entry : settings_) {
    if (entry.key == key) {
      entry.value_json = std::move(value_json);
      entry.tier = tier;
      entry.hot_reloadable = hot_reloadable;
      return;
    }
  }
  settings_.push_back(SettingValue{.key = std::move(key),
                                   .value_json = std::move(value_json),
                                   .tier = tier,
                                   .hot_reloadable = hot_reloadable});
}

void MemoryControlClient::set_model(ModelRecord record) { model_ = std::move(record); }

void MemoryControlClient::clear_model() { model_.reset(); }

auto MemoryControlClient::active_snapshot() -> Result<ActiveSnapshot> {
  return ActiveSnapshot{.active_version = 1,
                        .snapshot_digest_sha256 = std::string(64, '0'),
                        .settings = settings_};
}

auto MemoryControlClient::effective_model() -> Result<ModelRecord> {
  if (!model_.has_value()) {
    return std::unexpected(Error::make(
        ErrorCode::not_found,
        "no enabled model record: an operator has to add one on the models page and pick it as the default"));
  }
  return *model_;
}

}  // namespace cms::generate
