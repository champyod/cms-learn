#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <cms/api/settings_view.hpp>
#include <cms/api/settings_write.hpp>
#include <cms/api/web.hpp>
#include <cms/error.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// @brief The element id a region response carries, and the element a repaint replaces.
///
/// The page and the fragment name the same element, so a repaint lands on the region that was rendered and
/// never on the shell around it.
inline constexpr std::string_view REGION_ID = "settings-region";

/// @brief The one region a settings change repaints: the fields of the group that change touched.
struct SettingsRegion {
  /// The settings version the markup answers from, so a repaint can tell a stale answer from a current one.
  std::int64_t version{0};
  std::string group;
  std::string markup;
};

/// @brief The Inja source a region is rendered from: the fields of one group, with no page around them.
[[nodiscard]] auto settings_region_source() -> std::string_view;

/// @brief Builds the model `settings_region_source` renders.
///
/// @param locale The locale the region is rendered in.
/// @param settings The visible settings, already redacted by `visible_settings`.
/// @param group The group to render; a group with no offered setting renders an empty region.
/// @param version The snapshot version the values were read from.
/// @return The model, keyed the way the source reads it.
[[nodiscard]] nlohmann::json settings_region_model(const Locale& locale,
                                                   const std::vector<VisibleSetting>& settings,
                                                   std::string_view group, std::int64_t version);

/// @brief Whether a request asked for the region rather than the page.
///
/// @param htmx_request The `HX-Request` header, as the client sent it.
/// @return True when the client announced itself as a fragment request.
[[nodiscard]] bool is_region_request(std::string_view htmx_request);

/// @brief The group a change touched: the prefix of the first changed key.
///
/// @param changes The changes a form carried, in the order it sent them.
/// @return The group, or an empty string when the form carried no change at all.
[[nodiscard]] auto touched_group(const std::vector<SettingChange>& changes) -> std::string;

/// @brief Renders the region of @p group from the store's published snapshot.
///
/// @param store The settings the values are read from.
/// @param view The cached visible list; a secret is already redacted in it.
/// @param locale The locale the region is rendered in.
/// @param group The group to render.
/// @return The region, or the reason it could not be read or rendered.
[[nodiscard]] Result<SettingsRegion> settings_region(const SettingsStore& store, const SettingsView& view,
                                                     const Locale& locale, std::string_view group);

}  // namespace cms::api
