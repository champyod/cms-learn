#include "live_database.hpp"

#include <cms/api/approval.hpp>
#include <cms/api/settings_view.hpp>
#include <cms/api/settings_write.hpp>
#include <cms/seal.hpp>
#include <cms/db/connection.hpp>
#include <cms/db/transaction.hpp>
#include <cms/db/tables.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <sqlpp23/sqlpp23.h>

namespace {

using cms::test::has_live_database;
using cms::test::live_client;
using cms::test::live_database;

auto catalogue_path() -> std::string { return std::string{CMS_CATALOGUE_FILE}; }

/// The generated catalogue cannot change while the binary runs, so it is parsed once: a case that re-read it
/// would parse 108 entries for the answer the previous case already had.
auto shared_catalogue() -> const std::vector<cms::api::CatalogueEntry>& {
  static const auto loaded = [] {
    auto catalogue = cms::api::load_catalogue(catalogue_path());
    REQUIRE(catalogue.has_value());
    return *catalogue;
  }();
  return loaded;
}

/// One view for the binary: it rebuilds the visible list only when the snapshot version changes.
auto shared_view() -> const cms::api::SettingsView& {
  static const auto view = cms::api::SettingsView{shared_catalogue()};
  return view;
}

constexpr std::string_view OPERATOR = "bbbbbbbb-cccc-4ddd-8eee-ffffffff0001";

auto admin(std::string_view id) -> cms::api::Actor {
  return cms::api::Actor{.kind = std::string{"admin"}, .id = std::string{id}};
}


/// Creates the acting principal if it is not there. Idempotent because the cases share one database and Catch2
/// may run them in any order: a case that writes must not depend on another case having gone first.
/// The deployment's seal key in this binary: apply_settings seals a secret, and a process without a key must not be able
/// to write one, so the fixture configures the same key the api reads from CMSLEARN_SEAL_KEY (idempotent, same key).
constexpr std::string_view TEST_SEAL_KEY = "0123456789abcdef0123456789abcdef";
void given_operator() {
  const auto configured = cms::seal::configure(TEST_SEAL_KEY);
  REQUIRE(configured.has_value());
  auto database = live_database();
  for (const auto& row : database(sqlpp::select(cms::db::adminAccounts.id)
                                      .from(cms::db::adminAccounts)
                                      .where(cms::db::adminAccounts.id == std::string{OPERATOR}))) {
    (void)row;
    return;
  }
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = std::string{OPERATOR},
      cms::db::adminAccounts.handle = std::string{"settings_writer"},
      cms::db::adminAccounts.status = std::string{"active"}));
}

/// The snapshot the view caches against: its version must be the one the trigger keeps, or the view never rebuilds after a
/// write and every case that follows reads the value from before it.
auto stored_settings() -> cms::SettingsSnapshot {
  auto snapshot = cms::SettingsSnapshot{0, {}};
  auto database = live_database();
  for (const auto& row : database(sqlpp::select(cms::db::settingsMeta.version).from(cms::db::settingsMeta))) {
    snapshot.version = row.version;
  }
  for (const auto& row :
       database(sqlpp::select(cms::db::settings.key, cms::db::settings.valueText)
                    .from(cms::db::settings))) {
    snapshot.values.emplace(std::string{row.key}, std::string{row.valueText});
  }
  return snapshot;
}

auto visible(const std::string& key) -> cms::api::VisibleSetting {
  for (const auto& setting : *shared_view().for_snapshot(stored_settings())) {
    if (setting.key == key) {
      return setting;
    }
  }
  return {};
}

}  // namespace

TEST_CASE("only all and an unknown stored approval mode require approval", "[approval]") {
  const auto snapshot_with = [](std::string_view mode) {
    auto snapshot = cms::SettingsSnapshot{1, {}};
    snapshot.values.emplace("tasks.approval_mode", std::string{mode});
    return snapshot;
  };
  CHECK_FALSE(cms::api::generated_task_needs_approval(cms::SettingsSnapshot{1, {}}));
  CHECK_FALSE(cms::api::generated_task_needs_approval(snapshot_with("off")));
  CHECK_FALSE(cms::api::generated_task_needs_approval(snapshot_with("learner")));
  CHECK(cms::api::generated_task_needs_approval(snapshot_with("all")));
  CHECK(cms::api::generated_task_needs_approval(snapshot_with("sometimes")));
}

TEST_CASE("the site name accepts its own alphabet and refuses what would break a page",
          "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.name", "Example Academy").empty());
  // Thai consonants, vowels and marks: each code point is a multi-byte UTF-8 sequence, so a rule that
  // counted bytes rather than code points would refuse a name this short.
  CHECK(cms::api::key_refusal("site.name",
                              "\xE0\xB8\xA3\xE0\xB8\xB1\xE0\xB8\x9A"
                              "\xE0\xB8\xAA\xE0\xB8\xA1\xE0\xB8\xB1"
                              "\xE0\xB8\x84\xE0\xB8\xA3")
            .empty());
  CHECK(cms::api::key_refusal("site.name", "").empty());
  CHECK(cms::api::key_refusal("site.name",
                              std::string(cms::api::SITE_NAME_MAX_CODE_POINTS, 'a'))
            .empty());

  const auto newline = cms::api::key_refusal("site.name", "Example\nAcademy");
  CHECK(newline.find("site.name") != std::string::npos);
  CHECK(newline.find("control") != std::string::npos);

  const auto tab = cms::api::key_refusal("site.name", "Example\tAcademy");
  CHECK(tab.find("site.name") != std::string::npos);
  CHECK(tab.find("control") != std::string::npos);

  const auto remove = cms::api::key_refusal("site.name", "Example\x7F" "Academy");
  CHECK(remove.find("site.name") != std::string::npos);
  CHECK(remove.find("control") != std::string::npos);

  const auto too_long = cms::api::key_refusal(
      "site.name", std::string(cms::api::SITE_NAME_MAX_CODE_POINTS + 1, 'a'));
  CHECK(too_long.find("site.name") != std::string::npos);
  CHECK(too_long.find("120") != std::string::npos);

  const auto invalid_utf8 = cms::api::key_refusal("site.name", "bad \xC3");
  CHECK(invalid_utf8.find("site.name") != std::string::npos);
  CHECK(invalid_utf8.find("UTF-8") != std::string::npos);
}

TEST_CASE("the site tagline accepts its own alphabet and refuses what would break a page",
          "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.tagline", "Learn competitive programming").empty());
  // Thai consonants, vowels and marks: each code point is a multi-byte UTF-8 sequence, so a rule that
  // counted bytes rather than code points would refuse a tagline this short.
  CHECK(cms::api::key_refusal("site.tagline",
                              "\xE0\xB8\xA3\xE0\xB8\xB1\xE0\xB8\x9A"
                              "\xE0\xB8\xAA\xE0\xB8\xA1\xE0\xB8\xB1"
                              "\xE0\xB8\x84\xE0\xB8\xA3")
            .empty());
  CHECK(cms::api::key_refusal("site.tagline", "").empty());
  CHECK(cms::api::key_refusal("site.tagline", std::string(cms::api::TAGLINE_MAX_CODE_POINTS, 'a'))
            .empty());
  // Longer than a site name may be, still within the tagline's own cap.
  CHECK(cms::api::SITE_NAME_MAX_CODE_POINTS < cms::api::TAGLINE_MAX_CODE_POINTS);

  const auto too_long = cms::api::key_refusal(
      "site.tagline", std::string(cms::api::TAGLINE_MAX_CODE_POINTS + 1, 'a'));
  CHECK(too_long.find("site.tagline") != std::string::npos);
  CHECK(too_long.find("160") != std::string::npos);

  const auto newline = cms::api::key_refusal("site.tagline", "Line\nBreak");
  CHECK(newline.find("site.tagline") != std::string::npos);
  CHECK(newline.find("control") != std::string::npos);

  const auto remove = cms::api::key_refusal("site.tagline", "Tag\x7F" "line");
  CHECK(remove.find("site.tagline") != std::string::npos);
  CHECK(remove.find("control") != std::string::npos);

  const auto invalid_utf8 = cms::api::key_refusal("site.tagline", "bad \xC3");
  CHECK(invalid_utf8.find("site.tagline") != std::string::npos);
  CHECK(invalid_utf8.find("UTF-8") != std::string::npos);
}

TEST_CASE("the maintenance message accepts its own alphabet and refuses what would break a page",
          "[settings][write][unit]") {
  const auto key = std::string{"site.maintenance_message"};
  CHECK(cms::api::key_refusal(key, "Back at 10:00").empty());
  // Thai consonants, vowels and marks: each code point is a multi-byte UTF-8 sequence, so a rule that
  // counted bytes rather than code points would refuse a message this short.
  CHECK(cms::api::key_refusal(key,
                              "\xE0\xB8\xA3\xE0\xB8\xB1\xE0\xB8\x9A"
                              "\xE0\xB8\xAA\xE0\xB8\xA1\xE0\xB8\xB1"
                              "\xE0\xB8\x84\xE0\xB8\xA3")
            .empty());
  CHECK(cms::api::key_refusal(key, "").empty());
  CHECK(cms::api::key_refusal(key, std::string(500, 'a')).empty());

  const auto too_long = cms::api::key_refusal(key, std::string(501, 'a'));
  CHECK(too_long.find(key) != std::string::npos);
  CHECK(too_long.find("500") != std::string::npos);

  const auto newline = cms::api::key_refusal(key, "Line\nBreak");
  CHECK(newline.find(key) != std::string::npos);
  CHECK(newline.find("control") != std::string::npos);

  const auto tab = cms::api::key_refusal(key, "Scheduled\tbreak");
  CHECK(tab.find(key) != std::string::npos);
  CHECK(tab.find("control") != std::string::npos);

  const auto remove = cms::api::key_refusal(key, "Back\x7F" "Soon");
  CHECK(remove.find(key) != std::string::npos);
  CHECK(remove.find("control") != std::string::npos);

  const auto invalid_utf8 = cms::api::key_refusal(key, "bad \xC3");
  CHECK(invalid_utf8.find(key) != std::string::npos);
  CHECK(invalid_utf8.find("UTF-8") != std::string::npos);
}

TEST_CASE("a site base URL accepts one bare origin and refuses anything else",
          "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.base_url", "").empty());
  CHECK(cms::api::key_refusal("site.base_url", "https://school.example").empty());
  CHECK(cms::api::key_refusal("site.base_url", "http://localhost:8080").empty());
  CHECK(cms::api::key_refusal("site.base_url", std::string{"https://"} + std::string(247, 'a')).empty());

  CHECK(cms::api::key_refusal("site.base_url", "https://").find("site.base_url") != std::string::npos);
  CHECK(cms::api::key_refusal("site.base_url", "HTTPS://school.example").find("site.base_url") != std::string::npos);
  CHECK(cms::api::key_refusal("site.base_url", "https://school.example:0").find("site.base_url") != std::string::npos);
  CHECK(cms::api::key_refusal("site.base_url", "https://.").find("site.base_url") != std::string::npos);
  CHECK(cms::api::key_refusal("site.base_url", "https://foo..bar").find("site.base_url") != std::string::npos);
  CHECK(cms::api::key_refusal("site.base_url", std::string{"https://"} + std::string(248, 'a')).find("site.base_url") != std::string::npos);

  const auto refused = std::vector<std::string>{
      "javascript:alert(1)",
      "https://school.example/path",
      "https://user@school.example",
      "https://school.example?q=1",
      "https://school.example#f",
      "https://school.example:99999",
      "ftp://school.example",
      "https://school.example\n",
  };
  for (const auto& value : refused) {
    const auto refusal = cms::api::key_refusal("site.base_url", value);
    CHECK_FALSE(refusal.empty());
    CHECK(refusal.find("site.base_url") != std::string::npos);
  }
}

TEST_CASE("a site contact email accepts one bare address and refuses anything else",
          "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.contact_email", "").empty());
  CHECK(cms::api::key_refusal("site.contact_email", "school@example.org").empty());
  CHECK(cms::api::key_refusal("site.contact_email", "admin+tag@sub.example.org").empty());

  const auto refused = std::vector<std::string>{
      "not-an-email",
      "a@b?x=1",
      "a b@c.d",
      "<a@b.c>",
      "a@b..c",
      "a@b.c.",
      "@b.c",
      "a@",
      "a@@b.c",
      std::string(64, 'a') + "@" + std::string(188, 'b') + ".c",
      "school@example.org\n",
  };
  for (const auto& value : refused) {
    const auto refusal = cms::api::key_refusal("site.contact_email", value);
    CHECK_FALSE(refusal.empty());
    CHECK(refusal.find("site.contact_email") != std::string::npos);
  }
}

TEST_CASE("the site declares a comma-separated list of locale tags",
          "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.locales", "th,en").empty());
  CHECK(cms::api::key_refusal("site.locales", "en,th").empty());
  CHECK(cms::api::key_refusal("site.locales", "en,th,ja").empty());
  CHECK(cms::api::key_refusal("site.locales", "zh-hant,en").empty());
  CHECK(cms::api::key_refusal("site.locales", " en , th ").empty());

  const auto refused = std::vector<std::string>{
      "",
      "th,,en",
      "th,th",
      "EN",
      "th en",
      "en,th,",
      std::string(256, 'a'),
  };
  for (const auto& value : refused) {
    const auto refusal = cms::api::key_refusal("site.locales", value);
    CHECK_FALSE(refusal.empty());
    CHECK(refusal.find("site.locales") != std::string::npos);
  }

  const auto no_english = cms::api::key_refusal("site.locales", "th,ja");
  CHECK_FALSE(no_english.empty());
  CHECK(no_english.find("site.locales") != std::string::npos);
  CHECK(no_english.find("en") != std::string::npos);
}

TEST_CASE("the site locale default is one locale tag", "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.locale_default", "th").empty());
  CHECK(cms::api::key_refusal("site.locale_default", "en").empty());
  CHECK(cms::api::key_refusal("site.locale_default", "ja").empty());
  CHECK(cms::api::key_refusal("site.locale_default", "zh-hant").empty());

  const auto refused = std::vector<std::string>{
      "", "TH", "en_US", "x", "english", "th,en", "en ", "en\n", "en\t",
  };
  for (const auto& value : refused) {
    const auto refusal = cms::api::key_refusal("site.locale_default", value);
    CHECK_FALSE(refusal.empty());
    CHECK(refusal.find("site.locale_default") != std::string::npos);
  }
}

TEST_CASE("a site timezone is one name from the system IANA database", "[settings][write][unit]") {
  CHECK(cms::api::key_refusal("site.timezone", "Asia/Bangkok").empty());
  CHECK(cms::api::key_refusal("site.timezone", "UTC").empty());
  CHECK(cms::api::key_refusal("site.timezone", "Europe/London").empty());
  CHECK(cms::api::key_refusal("site.timezone", "America/New_York").empty());

  const auto refused = std::vector<std::string>{
      "",
      "Mars/Olympus",
      "../etc/passwd",
      "/etc/passwd",
      "Asia/Bangkok\n",
      "Invalid/Zone",
      "UTC ",
  };
  for (const auto& value : refused) {
    const auto refusal = cms::api::key_refusal("site.timezone", value);
    CHECK_FALSE(refusal.empty());
    CHECK(refusal.find("site.timezone") != std::string::npos);
  }
}

TEST_CASE("the default locale must be one of the declared locales", "[settings][write][unit]") {
  CHECK(cms::api::locale_pair_refusal("en,th,ja", "ja").empty());
  CHECK(cms::api::locale_pair_refusal("en,th,ja", "th").empty());

  const auto mismatch = cms::api::locale_pair_refusal("th,en", "fr");
  CHECK_FALSE(mismatch.empty());
  CHECK(mismatch.find("site.locale_default") != std::string::npos);
  CHECK(mismatch.find("site.locales") != std::string::npos);

  const auto empty_list = cms::api::locale_pair_refusal("", "en");
  CHECK_FALSE(empty_list.empty());
  CHECK(empty_list.find("site.locales") != std::string::npos);

  const auto empty_default = cms::api::locale_pair_refusal("th,en", "");
  CHECK_FALSE(empty_default.empty());
  CHECK(empty_default.find("site.locale_default") != std::string::npos);
}

TEST_CASE("a catalogued setting is written and read back", "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();
  auto transaction = cms::db::Transaction{*live_client()};
  const auto applied = cms::api::apply_settings(
      transaction.connection(), shared_catalogue(),
      {cms::api::SettingChange{.key = "site.name", .value = "CMS Learn Probe"}}, admin(OPERATOR));
  REQUIRE(applied.has_value());
  transaction.commit();

  CHECK(visible("site.name").value == "CMS Learn Probe");
}

TEST_CASE("a secret is stored and never read back", "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  auto transaction = cms::db::Transaction{*live_client()};
  const auto applied = cms::api::apply_settings(
      transaction.connection(), shared_catalogue(),
      {cms::api::SettingChange{.key = "mail.password", .value = "hunter2"}}, admin(OPERATOR));
  REQUIRE(applied.has_value());
  transaction.commit();

  // The value reached the table sealed — that is how a credential is rotated — and no reader may see it.
  const auto shown = visible("mail.password");
  CHECK(shown.tier == "secret");
  CHECK(shown.value == std::string{cms::api::REDACTED});

  const auto snapshot = stored_settings();
  const auto stored = snapshot.values.find("mail.password");
  REQUIRE(stored != snapshot.values.end());
  const auto& text = std::get<std::string>(stored->second);
  CHECK(text.starts_with(cms::seal::PREFIX));
  CHECK(text.find("hunter2") == std::string::npos);

  for (const auto& setting : *shared_view().for_snapshot(stored_settings())) {
    CHECK(setting.value != "hunter2");
  }
}

TEST_CASE("a key outside the catalogue is refused", "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  auto database = live_database();
  const auto refused = cms::api::apply_settings(
      database, shared_catalogue(), {cms::api::SettingChange{.key = "not.a.setting", .value = "x"}},
      admin(OPERATOR));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::invalid_argument);
}

TEST_CASE("a locale write must keep the default inside the declared locales",
          "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  auto database = live_database();
  const auto apply = [&](const std::vector<cms::api::SettingChange>& changes)
      -> cms::Result<void> {
    auto transaction = cms::db::Transaction{*live_client()};
    auto result = cms::api::apply_settings(transaction.connection(), shared_catalogue(), changes,
                                           admin(OPERATOR));
    if (result) {
      transaction.commit();
    }
    return result;
  };
  const auto stored_text = [&](std::string_view key) -> std::string {
    const auto snapshot = stored_settings();
    const auto found = snapshot.values.find(key);
    if (found == snapshot.values.end()) {
      return {};
    }
    const auto* text = std::get_if<std::string>(&found->second);
    return text == nullptr ? std::string{} : *text;
  };
  // Earlier cases in this binary may have left other values behind, so the pair is set to a known start.
  REQUIRE(apply({cms::api::SettingChange{.key = "site.locales", .value = "en,th"}}).has_value());
  REQUIRE(apply({cms::api::SettingChange{.key = "site.locale_default", .value = "en"}}).has_value());

  const auto declared = apply({cms::api::SettingChange{.key = "site.locales", .value = "en,th,ja"}});
  REQUIRE(declared.has_value());
  CHECK(stored_text("site.locales") == "en,th,ja");

  const auto outside = apply({cms::api::SettingChange{.key = "site.locale_default", .value = "fr"}});
  REQUIRE(!outside.has_value());
  CHECK(outside.error().code == cms::ErrorCode::invalid_argument);
  CHECK(outside.error().message.find("site.locale_default") != std::string::npos);
  // The refused default wrote no row.
  CHECK(stored_text("site.locale_default") == "en");

  const auto inside = apply({cms::api::SettingChange{.key = "site.locale_default", .value = "ja"}});
  REQUIRE(inside.has_value());
  CHECK(stored_text("site.locale_default") == "ja");

  // Dropping the stored default from the list is refused: the default would leave the declared set.
  const auto dropped = apply({cms::api::SettingChange{.key = "site.locales", .value = "en,th"}});
  REQUIRE(!dropped.has_value());
  CHECK(dropped.error().code == cms::ErrorCode::invalid_argument);
  CHECK(dropped.error().message.find("site.locales") != std::string::npos);
  CHECK(stored_text("site.locales") == "en,th,ja");
}

TEST_CASE("a value that does not match its kind is refused before anything is written",
          "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  auto database = live_database();
  const auto before = visible("site.name").value;
  const auto refused = cms::api::apply_settings(
      database, shared_catalogue(),
      {cms::api::SettingChange{.key = "site.name", .value = "written first"},
       cms::api::SettingChange{.key = "judge.enabled", .value = "yes"}},
      admin(OPERATOR));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("judge.enabled") != std::string::npos);
  // The valid row in the same request was not applied: validation happens before any write.
  CHECK(visible("site.name").value == before);
}

TEST_CASE("an approval mode outside its three values is refused and the three are accepted",
          "[settings][write][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  auto database = live_database();
  const auto refused = cms::api::apply_settings(
      database, shared_catalogue(),
      {cms::api::SettingChange{.key = "tasks.approval_mode", .value = "sometimes"}},
      admin(OPERATOR));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::invalid_argument);
  CHECK(refused.error().message.find("tasks.approval_mode") != std::string::npos);
  CHECK(refused.error().message.find("off") != std::string::npos);

  for (const auto* mode : {"off", "learner", "all"}) {
    auto transaction = cms::db::Transaction{*live_client()};
    const auto applied = cms::api::apply_settings(
        transaction.connection(), shared_catalogue(),
        {cms::api::SettingChange{.key = "tasks.approval_mode", .value = mode}}, admin(OPERATOR));
    CHECK(applied.has_value());
  }
}
