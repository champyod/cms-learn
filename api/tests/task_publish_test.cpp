#include "live_database.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <sqlpp23/sqlpp23.h>

#include <cms/api/authorize.hpp>
#include <cms/api/admin_actions.hpp>
#include <cms/api/task_publish.hpp>
#include <cms/db/tables.hpp>

namespace {

constexpr std::string_view PUBLISHER_ID = "e0000001-1111-4111-8111-000000000001";
constexpr std::string_view PUBLISHER_HANDLE = "task_publisher";
constexpr std::string_view PUBLISHER_ROLE_ID = "f0000001-1111-4111-8111-000000000001";
constexpr std::string_view PUBLISHER_ROLE_NAME = "task_publisher_role";
constexpr std::string_view CAPABILITY = "content:publish";
constexpr std::string_view WRITER_ID = "e0000002-1111-4111-8111-000000000002";
constexpr std::string_view WRITER_HANDLE = "task_writer_without_publish";
constexpr std::string_view WRITER_ROLE_ID = "f0000002-1111-4111-8111-000000000002";
constexpr std::string_view WRITER_ROLE_NAME = "task_writer_role";
constexpr std::string_view WRITER_CAPABILITY = "user:write";

/// The task a completed generation run leaves behind, named by the harness rather than guessed.
auto published_task() -> std::string {
  const auto* named = std::getenv("CMSLEAN_PUBLISH_TASK");
  return named == nullptr ? std::string{"nanogpt-run"} : std::string{named};
}

auto generation_job() -> std::int64_t {
  const auto* named = std::getenv("CMSLEAN_PUBLISH_JOB");
  return named == nullptr ? 1 : std::stoll(named);
}

auto seed_account(cms::db::connection& database, std::string_view id, std::string_view handle,
                  std::string_view role_id, std::string_view role_name, std::string_view capability) -> void {
  const auto one = sqlpp::value(1);
  auto already = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                                      .from(cms::db::adminAccounts)
                                      .where(cms::db::adminAccounts.id == std::string{id}))) {
    already = static_cast<std::int64_t>(row.a);
  }
  if (already > 0) {
    return;
  }
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = std::string{id},
      cms::db::adminAccounts.handle = std::string{handle},
      cms::db::adminAccounts.status = std::string{"active"}));
  database(sqlpp::insert_into(cms::db::roles).set(cms::db::roles.id = std::string{role_id},
                                                  cms::db::roles.name = std::string{role_name}));
  database(sqlpp::insert_into(cms::db::roleCapabilities).set(
      cms::db::roleCapabilities.roleId = std::string{role_id},
      cms::db::roleCapabilities.capability = std::string{capability}));
  database(sqlpp::insert_into(cms::db::adminRoles).set(
      cms::db::adminRoles.adminId = std::string{id},
      cms::db::adminRoles.roleId = std::string{role_id}));
}

auto seed_publisher(cms::db::connection& database) -> void {
  seed_account(database, PUBLISHER_ID, PUBLISHER_HANDLE, PUBLISHER_ROLE_ID, PUBLISHER_ROLE_NAME, CAPABILITY);
  seed_account(database, WRITER_ID, WRITER_HANDLE, WRITER_ROLE_ID, WRITER_ROLE_NAME, WRITER_CAPABILITY);
}

auto skip_without_database() -> void {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
}

auto count_rows(cms::db::connection& database, const auto& statement) -> std::int64_t {
  auto total = std::int64_t{0};
  for (const auto& row : database(statement)) {
    total = static_cast<std::int64_t>(row.a);
  }
  return total;
}

}  // namespace

// Integration, not live: this case reads the record a completed generation leaves behind, so it runs by hand
// against that database and the gate does not select it. A live case would need a specification row and a
// certificate it cannot seed, because both cite artefacts by identity.
TEST_CASE("a certified generation is copied into its task and published", "[publish][integration]") {
  skip_without_database();
  auto database = cms::test::live_database();
  seed_publisher(database);

  const auto task = published_task();
  const auto job = generation_job();
  const auto version = std::int64_t{1};
  const auto one = sqlpp::value(1);

  if (count_rows(database, sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                             .from(cms::db::tasks)
                             .where(cms::db::tasks.id == task)) == 0) {
    SKIP("no completed generation is left in this database");
  }

  const auto derived_limits = [&]() {
    auto values = std::pair<std::int64_t, std::int64_t>{0, 0};
    for (const auto& row : database(sqlpp::select(cms::db::generationSpecifications.timeLimitMs,
                                                  cms::db::generationSpecifications.memoryUsedLimitMb)
                                           .from(cms::db::generationSpecifications)
                                           .where(cms::db::generationSpecifications.jobId == job))) {
      values = {static_cast<std::int64_t>(row.timeLimitMs), static_cast<std::int64_t>(row.memoryUsedLimitMb)};
    }
    return values;
  }();

  // Through the operator's own action, so the capability check and the delegation are part of what passes.
  const auto published = cms::api::publish_task(
      database, cms::SettingsSnapshot{1, {}},
      cms::api::ActingAccount{.kind = "admin", .id = std::string{PUBLISHER_ID}},
      cms::api::PublishTaskRequest{.task_id = task, .task_version = version, .job_id = job});
  REQUIRE(published.has_value());
  CHECK(published->detail.find("published task") != std::string::npos);

  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                                 .from(cms::db::tasks)
                                 .where(cms::db::tasks.id == task &&
                                        cms::db::tasks.status == std::string{"published"})) == 1);

  auto copied = std::pair<std::int64_t, std::int64_t>{0, 0};
  for (const auto& row : database(sqlpp::select(cms::db::tasks.timeLimitMs, cms::db::tasks.memoryUsedLimitMb)
                                      .from(cms::db::tasks)
                                      .where(cms::db::tasks.id == task))) {
    copied = {static_cast<std::int64_t>(row.timeLimitMs), static_cast<std::int64_t>(row.memoryUsedLimitMb)};
  }
  CHECK(copied == derived_limits);

  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                                 .from(cms::db::taskSubtasks)
                                 .where(cms::db::taskSubtasks.taskId == task &&
                                        cms::db::taskSubtasks.points == 100)) == 1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                                 .from(cms::db::taskStatements)
                                 .where(cms::db::taskStatements.taskId == task)) == 2);
  auto titled = std::string{};
  for (const auto& row : database(sqlpp::select(cms::db::tasks.titleEn)
                                      .from(cms::db::tasks)
                                      .where(cms::db::tasks.id == task))) {
    titled = std::string{row.titleEn};
  }
  CHECK(!titled.empty());

  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(sqlpp::alias::a))
                                 .from(cms::db::taskVisibility)
                                 .where(cms::db::taskVisibility.taskId == task &&
                                        cms::db::taskVisibility.principalId == 0)) == 1);
}

TEST_CASE("publishing is refused without the capability", "[publish][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  seed_publisher(database);

  const auto published = cms::api::publish_task(
      database, cms::SettingsSnapshot{1, {}},
      cms::api::ActingAccount{.kind = "admin", .id = std::string{WRITER_ID}},
      cms::api::PublishTaskRequest{.task_id = published_task(), .task_version = std::int64_t{1},
                                   .job_id = generation_job()});

  REQUIRE(!published.has_value());
  CHECK(published.error().message.find("does not hold") != std::string::npos);
}
