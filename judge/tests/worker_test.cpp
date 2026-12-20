#include <cms/judge/worker.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <drogon/orm/DbClient.h>
#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/transaction.hpp>

namespace {

constexpr std::string_view ACCOUNT = "11111111-1111-4111-8111-111111111100";
constexpr std::string_view TASK_ID = "claim-worker-test";
constexpr std::int64_t TASK_VERSION = 1;
constexpr std::string_view STANDARD_TASK = "standard-probe-task";
constexpr std::string_view STANDARD_SETTING = "judge.cpp_standard";
constexpr std::string_view DETAIL_TASK = "verdict-detail-probe-task";
constexpr std::string_view DETAIL_SETTING = "judge.verdict_detail";
constexpr std::string_view STANDARD_ACTOR = "a1111111-2222-4333-8444-555555555555";
constexpr std::string_view WORKER = "worker-a";
constexpr std::string_view OTHER_WORKER = "worker-b";

auto has_live_database() -> bool { return std::getenv("CMSLEAN_TEST_DSN") != nullptr; }

/// One client for the whole binary: a second Drogon client in one process deadlocks its pool.
auto live_client() -> const std::shared_ptr<::drogon::orm::DbClient>& {
  const auto* dsn = std::getenv("CMSLEAN_TEST_DSN");
  REQUIRE(dsn != nullptr);
  static const auto client = ::drogon::orm::DbClient::newPgClient(dsn, 4);
  return client;
}

auto live_database() -> cms::db::connection {
  return cms::db::connection{std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = live_client()})};
}

auto given_account(cms::db::connection& database) -> void {
  for (const auto& row : database(sqlpp::select(cms::db::learnerAccounts.id)
                                      .from(cms::db::learnerAccounts)
                                      .where(cms::db::learnerAccounts.id == std::string{ACCOUNT}))) {
    (void)row;
    return;
  }
  // A submission belongs to a learner account, so the fixture that submits is a learner.
  database(sqlpp::insert_into(cms::db::learnerAccounts)
               .set(cms::db::learnerAccounts.id = std::string{ACCOUNT},
                    cms::db::learnerAccounts.handle = std::string{"claim_worker"},
                    cms::db::learnerAccounts.email = std::string{"claim_worker@example.org"},
                    cms::db::learnerAccounts.status = std::string{"active"}));
}

auto given_task(cms::db::connection& database) -> void {
  for (const auto& row :
       database(sqlpp::select(cms::db::tasks.id)
                    .from(cms::db::tasks)
                    .where(cms::db::tasks.id == std::string{TASK_ID} &&
                           cms::db::tasks.version == TASK_VERSION))) {
    (void)row;
    return;
  }
  database(sqlpp::insert_into(cms::db::tasks)
               .set(cms::db::tasks.id = std::string{TASK_ID},
                    cms::db::tasks.version = TASK_VERSION,
                    cms::db::tasks.status = std::string{"draft"},
                    cms::db::tasks.titleEn = std::string{"Claim probe"},
                    cms::db::tasks.titleTh = std::string{"ทดสอบการจองงาน"},
                    cms::db::tasks.difficulty = std::int64_t{800},
                    cms::db::tasks.timeLimitMs = std::int64_t{1000},
                    cms::db::tasks.memoryUsedLimitMb = std::int64_t{256},
                    cms::db::tasks.memoryReservedLimitMb = std::int64_t{512},
                    cms::db::tasks.checker = std::string{"standard"},
                    cms::db::tasks.origin = std::string{"original"},
                    cms::db::tasks.verification = std::string{"pending"},
                    cms::db::tasks.solution = std::string{"int main() { return 0; }"},
                    cms::db::tasks.contentHash = std::string(64, '0')));
}

/// A row inserted under a fixed id, deleted first so a second run against the same database starts from the
/// same state rather than failing on the primary key.
auto insert_submission(cms::db::connection& database, std::string_view id, std::string_view source)
    -> void {
  database(sqlpp::delete_from(cms::db::submissions).where(cms::db::submissions.id == std::string{id}));
  database(sqlpp::insert_into(cms::db::submissions)
               .set(cms::db::submissions.id = std::string{id},
                    cms::db::submissions.accountId = std::string{ACCOUNT},
                    cms::db::submissions.taskId = std::string{TASK_ID},
                    cms::db::submissions.taskVersion = TASK_VERSION,
                    cms::db::submissions.source = std::string{source}));
}

/// Takes every claimable row, so a case starts from a known-empty queue instead of the leftovers of the case
/// before it. Claimed rows stay claimed for the lease, so this terminates.
auto drain_queue(cms::db::connection& database) -> void {
  while (true) {
    const auto claim = cms::judge::claim_submission(database, WORKER);
    REQUIRE(claim.has_value());
    if (!claim->has_value()) {
      return;
    }
  }
}

auto backdate_claim(cms::db::connection& database, std::string_view id, std::chrono::minutes age)
    -> void {
  const auto moment = std::chrono::time_point_cast<cms::db::timestamp::duration>(
      std::chrono::system_clock::now() - age);
  database.execute_text("UPDATE submissions SET claimed_at = $1 WHERE id = $2",
                        {moment, std::string{id}});
}

auto is_claimed(cms::db::connection& database, std::string_view id) -> bool {
  for (const auto& row : database(sqlpp::select(cms::db::submissions.claimedBy)
                                      .from(cms::db::submissions)
                                      .where(cms::db::submissions.id == std::string{id}))) {
    return row.claimedBy.has_value();
  }
  return false;
}

/// Everything a claim case needs, from one call, so no case can forget a fixture and fail for that reason.
auto prepare(cms::db::connection& database) -> void {
  given_account(database);
  given_task(database);
  drain_queue(database);
}

}  // namespace

TEST_CASE("two claims take two different submissions", "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);

  insert_submission(database, "11111111-1111-4111-8111-111111111101", "int main() { return 1; }");
  insert_submission(database, "11111111-1111-4111-8111-111111111102", "int main() { return 2; }");

  const auto first = cms::judge::claim_submission(database, WORKER);
  REQUIRE(first.has_value());
  REQUIRE(first->has_value());
  const auto second = cms::judge::claim_submission(database, OTHER_WORKER);
  REQUIRE(second.has_value());
  REQUIRE(second->has_value());

  REQUIRE((*first)->id != (*second)->id);
  REQUIRE((*first)->account_id == ACCOUNT);
  REQUIRE((*first)->task_id == TASK_ID);
  REQUIRE((*first)->task_version == TASK_VERSION);
  REQUIRE(((*first)->source == "int main() { return 1; }" ||
           (*first)->source == "int main() { return 2; }"));
}

TEST_CASE("a claim on an empty queue returns nothing", "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);

  const auto claim = cms::judge::claim_submission(database, WORKER);
  REQUIRE(claim.has_value());
  REQUIRE_FALSE(claim->has_value());
}

TEST_CASE("an expired lease lets the row be claimed again", "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);

  constexpr std::string_view ROW = "11111111-1111-4111-8111-111111111103";
  insert_submission(database, ROW, "int main() { return 3; }");

  const auto first = cms::judge::claim_submission(database, WORKER);
  REQUIRE(first.has_value());
  REQUIRE(first->has_value());
  REQUIRE((*first)->id == ROW);

  backdate_claim(database, ROW, std::chrono::minutes{10});

  const auto again = cms::judge::claim_submission(database, OTHER_WORKER);
  REQUIRE(again.has_value());
  REQUIRE(again->has_value());
  REQUIRE((*again)->id == ROW);
}

TEST_CASE("a live lease is not taken by another worker", "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);

  constexpr std::string_view ROW = "11111111-1111-4111-8111-111111111104";
  insert_submission(database, ROW, "int main() { return 4; }");

  const auto first = cms::judge::claim_submission(database, WORKER);
  REQUIRE(first.has_value());
  REQUIRE(first->has_value());
  REQUIRE((*first)->id == ROW);

  const auto second = cms::judge::claim_submission(database, OTHER_WORKER);
  REQUIRE(second.has_value());
  REQUIRE_FALSE(second->has_value());
}

TEST_CASE("releasing a stale claim clears both columns and requeues the row", "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);

  constexpr std::string_view ROW = "11111111-1111-4111-8111-111111111105";
  insert_submission(database, ROW, "int main() { return 5; }");

  const auto first = cms::judge::claim_submission(database, WORKER);
  REQUIRE(first.has_value());
  REQUIRE(first->has_value());

  const auto fresh = cms::judge::release_stale_claims(database, cms::judge::CLAIM_LEASE);
  REQUIRE(fresh.has_value());
  REQUIRE(*fresh == 0);
  REQUIRE(is_claimed(database, ROW));

  backdate_claim(database, ROW, std::chrono::minutes{10});
  const auto released = cms::judge::release_stale_claims(database, cms::judge::CLAIM_LEASE);
  REQUIRE(released.has_value());
  REQUIRE(*released == 1);
  REQUIRE_FALSE(is_claimed(database, ROW));

  const auto again = cms::judge::claim_submission(database, OTHER_WORKER);
  REQUIRE(again.has_value());
  REQUIRE(again->has_value());
  REQUIRE((*again)->id == ROW);
}

TEST_CASE("an acceptance records the solve, and a later rejection keeps it",
          "[claim][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  prepare(database);
  database.execute_text("DELETE FROM progress WHERE account_id = $1::uuid", {std::string{ACCOUNT}});

  const auto accepted_id = std::string{"33333333-3333-4333-8333-333333333300"};
  insert_submission(database, accepted_id, "int main() { return 0; }");
  const auto claimed = cms::judge::claim_submission(database, WORKER);
  REQUIRE(claimed.has_value());
  REQUIRE(claimed->has_value());
  const auto accepted = cms::judge::finish_submission(
      database, claimed->value().id,
      cms::judge::Judgement{.verdict = cms::judge::SubmissionVerdict::accepted, .detail = "ok"});
  REQUIRE(accepted.has_value());

  auto status = std::string{};
  auto solved_at = std::optional<cms::db::timestamp>{};
  auto attempted_at = std::optional<cms::db::timestamp>{};
  const auto read_progress = [&]() {
    status.clear();
    solved_at.reset();
    attempted_at.reset();
    for (const auto& row : database(sqlpp::select(cms::db::progress.status, cms::db::progress.solvedAt,
                                                  cms::db::progress.attemptedAt)
                                        .from(cms::db::progress)
                                        .where(cms::db::progress.accountId == std::string{ACCOUNT} &&
                                               cms::db::progress.taskId == std::string{TASK_ID} &&
                                               cms::db::progress.taskVersion == TASK_VERSION))) {
      status = std::string{row.status};
      solved_at = row.solvedAt;
      attempted_at = row.attemptedAt;
    }
  };

  read_progress();
  CHECK(status == "solved");
  CHECK(solved_at.has_value());
  const auto first_solve = solved_at;

  // A rejected submission on the same task version must leave the row solved, with the same solve time.
  const auto rejected_id = std::string{"33333333-3333-4333-8333-333333333301"};
  insert_submission(database, rejected_id, "int main() { return 1; }");
  const auto re_claimed = cms::judge::claim_submission(database, WORKER);
  REQUIRE(re_claimed.has_value());
  REQUIRE(re_claimed->has_value());
  const auto rejected = cms::judge::finish_submission(
      database, re_claimed->value().id,
      cms::judge::Judgement{.verdict = cms::judge::SubmissionVerdict::wrong_answer, .detail = "wa"});
  REQUIRE(rejected.has_value());

  read_progress();
  CHECK(status == "solved");
  CHECK(solved_at == first_solve);
}

namespace {

/// The settings and field triggers refuse an unattributed write, so the fixture runs on one connection inside
/// a transaction that names the administrator making it.
template <typename Work>
auto as_administrator(const std::shared_ptr<::drogon::orm::DbClient>& client, Work&& work) -> void {
  auto transaction = cms::db::Transaction{*client};
  transaction.connection().execute_text(
      "SET LOCAL cms.actor_id = 'a1111111-2222-4333-8444-555555555555'", {});
  transaction.connection().execute_text("SET LOCAL cms.actor_kind = 'admin'", {});
  transaction.connection().execute_text("SET LOCAL cms.invoked_by = 'judge_test'", {});
  work(transaction.connection());
  transaction.commit();
}

auto seed_standard_fixtures(const std::shared_ptr<::drogon::orm::DbClient>& client) -> void {
  as_administrator(client, [](cms::db::connection& tx) {
    tx.execute_text("INSERT INTO task_types (id, title_en, position) VALUES ('batch', 'Batch', 1) "
                    "ON CONFLICT (id) DO NOTHING",
                    {});
    tx.execute_text(
        "INSERT INTO task_field_defs (task_type_id, key, kind, label_en, choices, position) "
        "VALUES ('batch', 'cpp_standard', 'choice', 'C++ standard', "
        "'[\"gnu++17\", \"c++17\", \"gnu++20\", \"c++20\"]'::jsonb, 70) "
        "ON CONFLICT (task_type_id, key) DO NOTHING",
        {});
    tx.execute_text("DELETE FROM task_field_values WHERE task_id = $1",
                    {std::string{STANDARD_TASK}});
    tx.execute_text("DELETE FROM tasks WHERE id = $1", {std::string{STANDARD_TASK}});
    tx.execute_text(
        "INSERT INTO tasks (id, version, task_type, status, title_en, title_th, difficulty, time_limit_ms, "
        "memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash) "
        "VALUES ($1, 1, 'batch', 'draft', 'Standard probe', 'probe', 800, 1000, 256, 512, 'token', 'original', "
        "'pending', '', repeat('0', 64))",
        {std::string{STANDARD_TASK}});
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{STANDARD_SETTING}});
  });
}

auto write_site_standard(const std::shared_ptr<::drogon::orm::DbClient>& client, std::string_view value)
    -> void {
  as_administrator(client, [value](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{STANDARD_SETTING}});
    tx.execute_text(
        "INSERT INTO settings (key, kind, value_text, description) "
        "VALUES ($1, 'text', $2, 'the standard probe')",
        {std::string{STANDARD_SETTING}, std::string{value}});
  });
}

auto clear_site_standard(const std::shared_ptr<::drogon::orm::DbClient>& client) -> void {
  as_administrator(client, [](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{STANDARD_SETTING}});
  });
}

auto write_task_field(const std::shared_ptr<::drogon::orm::DbClient>& client, std::string_view jsonb)
    -> void {
  as_administrator(client, [jsonb](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM task_field_values WHERE task_id = $1 AND task_version = 1 AND "
                    "field_key = 'cpp_standard'",
                    {std::string{STANDARD_TASK}});
    tx.execute_text(
        "INSERT INTO task_field_values (task_id, task_version, field_key, value) "
        "VALUES ($1, 1, 'cpp_standard', $2::jsonb)",
        {std::string{STANDARD_TASK}, std::string{jsonb}});
  });
}

auto seed_detail_fixtures(const std::shared_ptr<::drogon::orm::DbClient>& client) -> void {
  as_administrator(client, [](cms::db::connection& tx) {
    tx.execute_text("INSERT INTO task_types (id, title_en, position) VALUES ('batch', 'Batch', 1) "
                    "ON CONFLICT (id) DO NOTHING",
                    {});
    tx.execute_text(
        "INSERT INTO task_field_defs (task_type_id, key, kind, label_en, choices, position) "
        "VALUES ('batch', 'verdict_detail', 'choice', 'Verdict detail', "
        "'[\"1\", \"2\", \"3\", \"4\"]'::jsonb, 80) "
        "ON CONFLICT (task_type_id, key) DO NOTHING",
        {});
    tx.execute_text("DELETE FROM task_field_values WHERE task_id = $1",
                    {std::string{DETAIL_TASK}});
    tx.execute_text("DELETE FROM tasks WHERE id = $1", {std::string{DETAIL_TASK}});
    tx.execute_text(
        "INSERT INTO tasks (id, version, task_type, status, title_en, title_th, difficulty, time_limit_ms, "
        "memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash) "
        "VALUES ($1, 1, 'batch', 'draft', 'Detail probe', 'probe', 800, 1000, 256, 512, 'token', 'original', "
        "'pending', '', repeat('0', 64))",
        {std::string{DETAIL_TASK}});
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{DETAIL_SETTING}});
  });
}

auto write_site_detail(const std::shared_ptr<::drogon::orm::DbClient>& client, std::string_view value)
    -> void {
  as_administrator(client, [value](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{DETAIL_SETTING}});
    tx.execute_text(
        "INSERT INTO settings (key, kind, value_text, description) "
        "VALUES ($1, 'int', $2, 'the verdict detail probe')",
        {std::string{DETAIL_SETTING}, std::string{value}});
  });
}

auto write_task_detail(const std::shared_ptr<::drogon::orm::DbClient>& client, std::string_view jsonb)
    -> void {
  as_administrator(client, [jsonb](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM task_field_values WHERE task_id = $1 AND task_version = 1 AND "
                    "field_key = 'verdict_detail'",
                    {std::string{DETAIL_TASK}});
    tx.execute_text(
        "INSERT INTO task_field_values (task_id, task_version, field_key, value) "
        "VALUES ($1, 1, 'verdict_detail', $2::jsonb)",
        {std::string{DETAIL_TASK}, std::string{jsonb}});
  });
}

auto clear_detail_fixtures(const std::shared_ptr<::drogon::orm::DbClient>& client) -> void {
  as_administrator(client, [](cms::db::connection& tx) {
    tx.execute_text("DELETE FROM settings WHERE key = $1", {std::string{DETAIL_SETTING}});
    tx.execute_text("DELETE FROM task_field_values WHERE task_id = $1", {std::string{DETAIL_TASK}});
  });
}

auto insert_detail_submission(cms::db::connection& database, std::string_view id) -> void {
  database(sqlpp::delete_from(cms::db::submissions).where(cms::db::submissions.id == std::string{id}));
  database(sqlpp::insert_into(cms::db::submissions)
               .set(cms::db::submissions.id = std::string{id},
                    cms::db::submissions.accountId = std::string{ACCOUNT},
                    cms::db::submissions.taskId = std::string{DETAIL_TASK},
                    cms::db::submissions.taskVersion = TASK_VERSION,
                    cms::db::submissions.source = std::string{"int main() { return 1; }"}));
}

auto stored_detail(cms::db::connection& database, std::string_view id) -> std::string {
  for (const auto& row : database(sqlpp::select(cms::db::submissions.verdictDetail)
                                      .from(cms::db::submissions)
                                      .where(cms::db::submissions.id == std::string{id}))) {
    return row.verdictDetail.has_value() ? std::string{*row.verdictDetail} : std::string{};
  }
  return {};
}

}  // namespace

TEST_CASE("the standard the compiler is handed is the task's, then the site's, both read from rows",
          "[claim][standard][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  const auto& client = live_client();
  // The audited writes below name this administrator, and audit_events carries a foreign key to the row, so
  // the account exists before anything it signs.
  database.execute_text("INSERT INTO admin_accounts (id, handle, status) "
                        "VALUES ($1::uuid, 'standard_probe', 'active') ON CONFLICT (id) DO NOTHING",
                        {std::string{STANDARD_ACTOR}});
  seed_standard_fixtures(client);

  // Level one, with no row at all: the site's answer is the declared default shared with the api and the
  // catalogue, and what the compiler is handed is read from the compile arguments, not from the value.
  const auto defaulted = cms::judge::site_cpp_standard(database);
  REQUIRE(defaulted.has_value());
  CHECK(*defaulted == "gnu++17");
  const auto silent_task = cms::judge::task_cpp_standard(database, STANDARD_TASK, TASK_VERSION);
  REQUIRE(silent_task.has_value());
  CHECK(!silent_task->has_value());
  const auto defaulted_standard = cms::judge::resolve_cpp_standard(*defaulted, "");
  REQUIRE(defaulted_standard.has_value());
  auto task = cms::judge::TaskRun{};
  task.cpp_standard = *defaulted_standard;
  CHECK(cms::judge::compile_arguments(task).front() == "-std=gnu++17");

  // Level one again, with the site setting written by a statement the settings triggers accept.
  write_site_standard(client, "gnu++20");
  const auto site = cms::judge::site_cpp_standard(database);
  REQUIRE(site.has_value());
  CHECK(*site == "gnu++20");
  const auto from_site = cms::judge::resolve_cpp_standard(*site, "");
  REQUIRE(from_site.has_value());
  task.cpp_standard = *from_site;
  CHECK(cms::judge::compile_arguments(task).front() == "-std=gnu++20");

  // Level two: the task's own field wins over the site setting, and the argument says so.
  write_task_field(client, "\"gnu++17\"");
  const auto field = cms::judge::task_cpp_standard(database, STANDARD_TASK, TASK_VERSION);
  REQUIRE(field.has_value());
  REQUIRE(field->has_value());
  CHECK(*field == "gnu++17");
  const auto from_task = cms::judge::resolve_cpp_standard(*site, **field);
  REQUIRE(from_task.has_value());
  CHECK(*from_task == "gnu++17");
  task.cpp_standard = *from_task;
  CHECK(cms::judge::compile_arguments(task).front() == "-std=gnu++17");

  // A bad row is refused by name at the boundary, so it never becomes an argument.
  write_site_standard(client, "c++99");
  const auto bad_site = cms::judge::site_cpp_standard(database);
  REQUIRE(bad_site.has_value());
  CHECK(*bad_site == "c++99");
  const auto refused_site = cms::judge::resolve_cpp_standard(*bad_site, "");
  REQUIRE(!refused_site.has_value());
  CHECK(refused_site.error().code == cms::ErrorCode::invalid_argument);
  CHECK(refused_site.error().message.find("c++99") != std::string::npos);

  write_task_field(client, "\"c++2b\"");
  const auto bad_field = cms::judge::task_cpp_standard(database, STANDARD_TASK, TASK_VERSION);
  REQUIRE(bad_field.has_value());
  REQUIRE(bad_field->has_value());
  CHECK(*bad_field == "c++2b");
  const auto refused_field = cms::judge::resolve_cpp_standard(*site, **bad_field);
  REQUIRE(!refused_field.has_value());
  CHECK(refused_field.error().message.find("c++2b") != std::string::npos);

  clear_site_standard(client);
}

TEST_CASE("the detail level the site and the task name is the level the stored verdict shows",
          "[claim][verdict-detail][live]") {
  if (!has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = live_database();
  const auto& client = live_client();
  // The audited writes below name this administrator, and audit_events carries a foreign key to the row.
  database.execute_text("INSERT INTO admin_accounts (id, handle, status) "
                        "VALUES ($1::uuid, 'detail_probe', 'active') ON CONFLICT (id) DO NOTHING",
                        {std::string{STANDARD_ACTOR}});
  given_account(database);
  seed_detail_fixtures(client);

  // With no row at all, the declared default is 3: the failing case named with its runtime.
  const auto defaulted = cms::judge::site_verdict_detail(database);
  REQUIRE(defaulted.has_value());
  CHECK(*defaulted == "3");
  const auto silent_task = cms::judge::task_verdict_detail(database, DETAIL_TASK, TASK_VERSION);
  REQUIRE(silent_task.has_value());
  CHECK(!silent_task->has_value());
  const auto defaulted_level = cms::judge::resolve_verdict_detail(*defaulted, "");
  REQUIRE(defaulted_level.has_value());
  CHECK(*defaulted_level == cms::judge::VerdictDetail::failing_case_runtime);

  // Level 1: the site row names the word only, and the stored row is exactly that word.
  write_site_detail(client, "1");
  const auto site_one = cms::judge::site_verdict_detail(database);
  REQUIRE(site_one.has_value());
  CHECK(*site_one == "1");
  const auto level_one = cms::judge::resolve_verdict_detail(*site_one, "");
  REQUIRE(level_one.has_value());
  CHECK(*level_one == cms::judge::VerdictDetail::verdict_only);

  const auto failure = cms::judge::FailingCase{.number = 2,
                                               .runtime = "31 ms",
                                               .reason = {},
                                               .input = "4 7\n",
                                               .expected = "11\n",
                                               .actual = "12\n"};
  const auto word = cms::judge::failing_case_detail(
      *level_one, cms::judge::SubmissionVerdict::wrong_answer, failure);
  CHECK(word == "wrong_answer");
  constexpr std::string_view FIRST_ROW = "44444444-4444-4444-8444-444444444401";
  insert_detail_submission(database, FIRST_ROW);
  const auto wrote_word = cms::judge::finish_submission(
      database, FIRST_ROW,
      cms::judge::Judgement{.verdict = cms::judge::SubmissionVerdict::wrong_answer, .detail = word});
  REQUIRE(wrote_word.has_value());
  CHECK(stored_detail(database, FIRST_ROW) == "wrong_answer");

  // The task's field wins over the site's, and level 4's data — cut, with the cut said — is what is stored.
  write_site_detail(client, "2");
  write_task_detail(client, "\"4\"");
  const auto site_two = cms::judge::site_verdict_detail(database);
  REQUIRE(site_two.has_value());
  CHECK(*site_two == "2");
  const auto field_four = cms::judge::task_verdict_detail(database, DETAIL_TASK, TASK_VERSION);
  REQUIRE(field_four.has_value());
  REQUIRE(field_four->has_value());
  CHECK(*field_four == "4");
  const auto level_four = cms::judge::resolve_verdict_detail(*site_two, **field_four);
  REQUIRE(level_four.has_value());
  CHECK(*level_four == cms::judge::VerdictDetail::failing_case_data);

  const auto long_actual = std::string(1000, 'y');
  const auto data_failure = cms::judge::FailingCase{.number = 2,
                                                    .runtime = "31 ms",
                                                    .reason = {},
                                                    .input = "4 7\n",
                                                    .expected = "11\n",
                                                    .actual = long_actual};
  const auto data = cms::judge::failing_case_detail(
      *level_four, cms::judge::SubmissionVerdict::wrong_answer, data_failure);
  CHECK(data.find("case 2") != std::string::npos);
  CHECK(data.find("input: 4 7") != std::string::npos);
  CHECK(data.find("expected: 11") != std::string::npos);
  CHECK(data.find("cut") != std::string::npos);
  CHECK(data.size() < 2000);
  constexpr std::string_view SECOND_ROW = "44444444-4444-4444-8444-444444444402";
  insert_detail_submission(database, SECOND_ROW);
  const auto wrote_data = cms::judge::finish_submission(
      database, SECOND_ROW,
      cms::judge::Judgement{.verdict = cms::judge::SubmissionVerdict::wrong_answer, .detail = data});
  REQUIRE(wrote_data.has_value());
  const auto stored = stored_detail(database, SECOND_ROW);
  CHECK(stored == data);
  CHECK(stored.size() < 2000);

  // A level outside 1-4 is refused by name, so it never reaches the stored row.
  write_site_detail(client, "0");
  const auto bad_site = cms::judge::site_verdict_detail(database);
  REQUIRE(bad_site.has_value());
  CHECK(*bad_site == "0");
  const auto refused_site = cms::judge::resolve_verdict_detail(*bad_site, "");
  REQUIRE(!refused_site.has_value());
  CHECK(refused_site.error().message.find('0') != std::string::npos);
  write_task_detail(client, "\"9\"");
  const auto bad_field = cms::judge::task_verdict_detail(database, DETAIL_TASK, TASK_VERSION);
  REQUIRE(bad_field.has_value());
  REQUIRE(bad_field->has_value());
  CHECK(*bad_field == "9");
  const auto refused_field = cms::judge::resolve_verdict_detail(*bad_site, **bad_field);
  REQUIRE(!refused_field.has_value());
  CHECK(refused_field.error().message.find('9') != std::string::npos);

  clear_detail_fixtures(client);
}
