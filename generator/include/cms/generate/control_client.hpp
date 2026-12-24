#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/generate/model.hpp>

namespace cms::generate {

/// @brief One setting returned by ControlService::GetActiveSnapshot.
struct SettingValue {
  std::string key;
  std::string value_json;
  std::int32_t tier{0};
  bool hot_reloadable{false};
};

/// @brief The control service's active configuration snapshot.
struct ActiveSnapshot {
  std::int64_t active_version{0};
  std::string snapshot_digest_sha256;
  std::vector<SettingValue> settings;
};

/// @brief Port to ControlService, including the operator's effective model record.
class ControlClient : public ModelRecordSource {
 public:
  ~ControlClient() override = default;

  /// @return The active configuration snapshot.
  [[nodiscard]] virtual auto active_snapshot() -> Result<ActiveSnapshot> = 0;
};

/// @brief In-memory control client used by tests and local wiring.
class MemoryControlClient final : public ControlClient {
 public:
  void set_setting(std::string key, std::string value_json, std::int32_t tier = 0,
                   bool hot_reloadable = true);
  void set_model(ModelRecord record);
  void clear_model();

  [[nodiscard]] auto active_snapshot() -> Result<ActiveSnapshot> override;
  [[nodiscard]] auto effective_model() -> Result<ModelRecord> override;

 private:
  std::vector<SettingValue> settings_;
  std::optional<ModelRecord> model_;
};

}  // namespace cms::generate
