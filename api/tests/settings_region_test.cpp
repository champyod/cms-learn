#include <cms/api/settings_page.hpp>
#include <cms/api/settings_region.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

auto catalogue_path() -> std::string { return std::string{CMS_CATALOGUE_FILE}; }

/// The catalogue and one redacted snapshot, read once: both are immutable while the binary runs.
struct Fixture {
  std::vector<cms::api::CatalogueEntry> catalogue;
  cms::SettingsSnapshot snapshot;
  std::vector<cms::api::VisibleSetting> visible;
};

auto fixture() -> const Fixture& {
  static const auto shared = [] {
    auto built = Fixture{};
    auto catalogue = cms::api::load_catalogue(catalogue_path());
    if (catalogue) {
      built.catalogue = std::move(*catalogue);
    }
    built.snapshot.version = 7;
    built.snapshot.values.emplace("site.name", std::string{"CMS Learn"});
    built.snapshot.values.emplace("judge.time_limit_ms", std::int64_t{1000});
    built.snapshot.values.emplace("mail.password", std::string{"sealed:v1:hunter2"});
    built.visible = cms::api::visible_settings(built.catalogue, built.snapshot);
    return built;
  }();
  return shared;
}

auto rendered(std::string_view group, std::string_view locale_code)
    -> std::string {
  const auto markup = cms::api::render_fragment(
      cms::api::settings_region_source(),
      cms::api::settings_region_model(cms::api::Locale{.code = std::string{locale_code}},
                                      fixture().visible, group, fixture().snapshot.version));
  REQUIRE(markup.has_value());
  return *markup;
}

auto keys_of(const nlohmann::json& fields) -> std::vector<std::string> {
  auto keys = std::vector<std::string>{};
  for (const auto& field : fields) {
    keys.push_back(field.value("key", std::string{}));
  }
  return keys;
}

}  // namespace

TEST_CASE("the region carries the fields of the group a change touched", "[settings][region]") {
  const auto markup = rendered("site", "en");
  CHECK(markup.find("id=\"settings-region\"") != std::string::npos);
  CHECK(markup.find("data-group=\"site\"") != std::string::npos);
  CHECK(markup.find("data-version=\"7\"") != std::string::npos);
  CHECK(markup.find("name=\"site.name\"") != std::string::npos);
  CHECK(markup.find("name=\"judge.time_limit_ms\"") == std::string::npos);
}

TEST_CASE("the region is not a page", "[settings][region]") {
  const auto markup = rendered("site", "en");
  for (const auto* shell : {"<!doctype", "<html", "<head", "<header", "<footer", "<nav"}) {
    INFO("shell marker: " << shell);
    CHECK(markup.find(shell) == std::string::npos);
  }
}

TEST_CASE("a secret is rendered sealed and never as its value", "[settings][region]") {
  const auto markup = rendered("mail", "en");
  CHECK(markup.find("name=\"mail.password\"") != std::string::npos);
  CHECK(markup.find("sealed") != std::string::npos);
  CHECK(markup.find("hunter2") == std::string::npos);
  CHECK(markup.find("sealed:v1") == std::string::npos);
}

TEST_CASE("the region answers in the locale the request asked for", "[settings][region]") {
  CHECK(rendered("mail", "th").find("เก็บไว้แบบ sealed") != std::string::npos);
  CHECK(rendered("mail", "en").find("Stored sealed") != std::string::npos);
}

TEST_CASE("the page and the region build their fields the same way", "[settings][region]") {
  const auto page = cms::api::settings_model(cms::api::Locale{}, "CMS Learn", fixture().visible, "site");
  const auto region = cms::api::settings_region_model(cms::api::Locale{}, fixture().visible, "site", 7);
  CHECK(keys_of(page["settings"]) == keys_of(region["settings"]));
  REQUIRE(!keys_of(region["settings"]).empty());
  CHECK(page["settings"][0].value("scope", std::string{}) ==
        region["settings"][0].value("scope", std::string{}));
  CHECK(page["settings"][0].value("effect", std::string{}) ==
        region["settings"][0].value("effect", std::string{}));
}

TEST_CASE("a group with no offered setting renders an empty region", "[settings][region]") {
  const auto region = cms::api::settings_region_model(cms::api::Locale{}, fixture().visible, "backup", 7);
  CHECK(region["settings"].empty());
  CHECK(region["group"] == "backup");
}

TEST_CASE("a change names the group it touched", "[settings][region]") {
  using cms::api::SettingChange;
  CHECK(cms::api::touched_group({SettingChange{.key = "site.name", .value = "x"}}) == "site");
  CHECK(cms::api::touched_group({SettingChange{.key = "mail.port", .value = "25"},
                                 SettingChange{.key = "site.name", .value = "x"}}) == "mail");
  CHECK(cms::api::touched_group({}).empty());
}

TEST_CASE("only a fragment request is answered with a region", "[settings][region]") {
  CHECK(cms::api::is_region_request("true"));
  CHECK_FALSE(cms::api::is_region_request(""));
  CHECK_FALSE(cms::api::is_region_request("false"));
}
