#include <cms/api/settings_region.hpp>

#include <cms/api/settings_catalogue.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/web.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cms::api {

auto settings_region_source() -> std::string_view {
  return R"INJA(<ul class="contents" id="{{ region_id }}" data-group="{{ group }}" data-version="{{ version }}">{% for setting in settings %}<div class="form-control"><label class="label" for="{{ setting.key }}"><span class="label-text">{{ setting.description }}</span><span class="label-text-alt opacity-60">{{ setting.tier }}</span></label><p class="mb-1 text-xs opacity-70" data-scope="{{ setting.scope }}" data-permission="{{ setting.permission }}" data-effect="{{ setting.effect }}" data-sealed="{{ setting.sealed }}">{{ setting.scope }} · {{ setting.permission }} · {{ setting.effect }}{% if setting.sealed %} · stored sealed{% endif %}</p>{% if setting.tier == "secret" %}<input id="{{ setting.key }}" type="password" class="input input-bordered w-full" autoComplete="new-password" name="{{ setting.key }}"/><label class="label"><span class="label-text-alt">{{ secret_hint }}</span></label>{% else %}<input id="{{ setting.key }}" type="text" class="input input-bordered w-full" name="{{ setting.key }}" value="{{ setting.value }}"/>{% endif %}</div>{% endfor %}</ul>)INJA";
}

nlohmann::json settings_region_model(const Locale& locale, const std::vector<VisibleSetting>& settings,
                                     std::string_view group, std::int64_t version) {
  auto data = nlohmann::json{{"region_id", std::string{REGION_ID}},
                             {"group", std::string{group}},
                             {"version", version},
                             {"secret_hint", secret_hint_label(locale)},
                             {"settings", nlohmann::json::array()}};
  for (const auto& setting : settings) {
    if (!is_implemented(setting.key) || setting_scope(setting.key) != group) {
      continue;
    }
    data["settings"].push_back(setting_field(setting, locale));
  }
  return data;
}

bool is_region_request(std::string_view htmx_request) { return htmx_request == "true"; }

auto touched_group(const std::vector<SettingChange>& changes) -> std::string {
  if (changes.empty()) {
    return std::string{};
  }
  return setting_scope(changes.front().key);
}

auto settings_region(const SettingsStore& store, const SettingsView& view, const Locale& locale,
                     std::string_view group) -> Result<SettingsRegion> {
  const auto snapshot = store.load();
  if (snapshot == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "the settings snapshot is not published yet"));
  }
  const auto markup = render_fragment(
      settings_region_source(),
      settings_region_model(locale, *view.for_snapshot(*snapshot), group, snapshot->version));
  if (!markup) {
    return std::unexpected(markup.error());
  }
  return SettingsRegion{.version = snapshot->version, .group = std::string{group}, .markup = *markup};
}

}  // namespace cms::api
