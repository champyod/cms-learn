#pragma once

// The live-database rule is captured once at process start so a test that mutates an unrelated environment key
// cannot make later cases fail inside live_client(). The names stay in this tree's namespace for every case.

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <drogon/orm/DbClient.h>

#include <cms/db/connection.hpp>

namespace cms::generate::test {

constexpr char LIVE_DATABASE_VARIABLE[] = "CMSLEAN_TEST_DSN";
constexpr int LIVE_DATABASE_CONNECTIONS = 4;

[[nodiscard]] inline auto captured_live_dsn() -> const std::string* {
  static const auto value = []() -> std::optional<std::string> {
    const auto* dsn = std::getenv(LIVE_DATABASE_VARIABLE);
    if (dsn == nullptr) {
      return std::nullopt;
    }
    return std::string{dsn};
  }();
  return value.has_value() ? &*value : nullptr;
}

[[nodiscard]] inline auto has_live_database() -> bool {
  return captured_live_dsn() != nullptr;
}

[[nodiscard]] inline auto live_client() -> const std::shared_ptr<::drogon::orm::DbClient>& {
  const auto* dsn = captured_live_dsn();
  REQUIRE(dsn != nullptr);
  // Leaked on purpose: Drogon's pool teardown deadlocks when no case ever issued a query.
  static const auto* const owner = new std::shared_ptr<::drogon::orm::DbClient>(
      ::drogon::orm::DbClient::newPgClient(*dsn, LIVE_DATABASE_CONNECTIONS));
  static const auto client = *owner;
  return client;
}

[[nodiscard]] inline auto live_database() -> cms::db::connection {
  return cms::db::connection{std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = live_client()})};
}

[[nodiscard]] inline auto live_config() -> std::shared_ptr<const cms::db::connection_config> {
  return std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = live_client()});
}

}  // namespace cms::generate::test
