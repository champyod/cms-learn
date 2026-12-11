#include "live_database.hpp"

#include <cms/api/settings_source.hpp>
#include <cms/api/settings_view.hpp>
#include <cms/api/settings_watcher.hpp>
#include <cms/api/settings_write.hpp>
#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/transaction.hpp>
#include <cms/settings_read.hpp>
#include <cms/settings_snapshot.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include <sqlpp23/sqlpp23.h>

namespace {

using cms::test::has_live_database;
using cms::test::live_client;
using cms::test::live_database;

constexpr std::string_view OPERATOR = "bbbbbbbb-cccc-4ddd-8eee-ffffffff0003";

auto admin() -> cms::api::Actor {
  return cms::api::Actor{.kind = std::string{"admin"}, .id = std::string{OPERATOR}};
}

auto catalogue_path() -> std::string { return std::string{CMS_CATALOGUE_FILE}; }

auto catalogue() -> const std::vector<cms::api::CatalogueEntry>& {
  static const auto loaded = [] {
    auto parsed = cms::api::load_catalogue(catalogue_path());
    REQUIRE(parsed.has_value());
    return *parsed;
  }();
  return loaded;
}

/// The acting principal, created once for this binary: Catch2 may run cases in any order, so a case that writes
/// must not depend on another having gone first.
void given_operator() {
  auto database = live_database();
  for (const auto& row : database(sqlpp::select(cms::db::adminAccounts.id)
                                      .from(cms::db::adminAccounts)
                                      .where(cms::db::adminAccounts.id == std::string{OPERATOR}))) {
    (void)row;
    return;
  }
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = std::string{OPERATOR},
      cms::db::adminAccounts.handle = std::string{"settings_watcher"},
      cms::db::adminAccounts.status = std::string{"active"}));
}

/// The libpq connection string the watcher listens on, which is the same one the harness handed this binary.
auto dsn() -> std::string {
  const char* const value = std::getenv("CMSLEAN_TEST_DSN");
  return value == nullptr ? std::string{} : std::string{value};
}

/// Waits, bounded, until @p ready holds. The watcher reacts to a notification in milliseconds and has a one-second
/// poll as its backstop, so this window covers both without leaving a test that hangs when neither arrives.
template <class Predicate>
auto wait_until(Predicate ready, std::chrono::seconds limit) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
  }
  return ready();
}

}  // namespace

TEST_CASE("a settings write reaches a running process without a restart", "[settings][watch][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  given_operator();

  // A store that has published nothing yet: the process starts before the operator's change.
  const auto initial = std::make_shared<const cms::SettingsSnapshot>(cms::SettingsSnapshot{0, {}});
  auto store = std::make_shared<cms::SettingsStore>(initial);

  // Its own connection: the watcher reloads on a thread, and a connection shared with the test would be used from
  // two threads at once.
  auto watcher_database = live_database();
  auto watcher = cms::api::SettingsWatcher{watcher_database, store, dsn(), 1};
  watcher.start();

  auto transaction = cms::db::Transaction{*live_client()};
  const auto applied = cms::api::apply_settings(
      transaction.connection(), catalogue(),
      {cms::api::SettingChange{.key = "site.tagline", .value = "Watch Probe"}}, admin());
  REQUIRE(applied.has_value());
  transaction.commit();

  // The change must reach the running process: a new version published, and the value readable through the one
  // reader. A change that silently never applies is the failure this watcher exists to prevent.
  REQUIRE(wait_until([&store] { return store->version() > 0; }, std::chrono::seconds{10}));
  const auto published = store->load();
  REQUIRE(published != nullptr);
  CHECK(cms::setting_text(*published, "site.tagline") == "Watch Probe");

  watcher.stop();
}
