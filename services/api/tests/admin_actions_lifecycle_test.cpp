#include "live_database.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <sqlpp23/sqlpp23.h>

#include <cms/api/admin_actions.hpp>
#include <cms/api/admin_routes.hpp>
#include <cms/api/accounts.hpp>
#include <cms/db/tables.hpp>
#include <cms/settings_snapshot.hpp>

namespace {

SQLPP_CREATE_NAME_TAG(row_count);

constexpr std::string_view WRITER_ID = "a0000001-1111-4111-8111-000000000001";
constexpr std::string_view WRITER_HANDLE = "actions_writer";
constexpr std::string_view WRITER_ROLE_ID = "b0000001-1111-4111-8111-000000000001";
constexpr std::string_view APPROVER_ID = "a0000002-1111-4111-8111-000000000002";
constexpr std::string_view APPROVER_HANDLE = "actions_approver";
constexpr std::string_view APPROVER_ROLE_ID = "b0000002-1111-4111-8111-000000000002";
constexpr std::string_view TARGET_ID = "a0000004-1111-4111-8111-000000000004";
constexpr std::string_view TARGET_HANDLE = "actions_revoke_target";
constexpr std::string_view SYSTEM_ID = "c0000001-1111-4111-8111-000000000001";
constexpr std::string_view PENDING_LEARNER_ID = "d0000001-1111-4111-8111-000000000001";
constexpr std::string_view PENDING_LEARNER_HANDLE = "actions_pending";
constexpr std::string_view PENDING_LEARNER_EMAIL = "actions-pending@example.org";
constexpr std::string_view SYSTEM_PENDING_ID = "d0000004-1111-4111-8111-000000000004";
constexpr std::string_view SYSTEM_PENDING_HANDLE = "actions_system_pending";
constexpr std::string_view SYSTEM_PENDING_EMAIL = "actions-system-pending@example.org";
constexpr std::string_view EMAILED_LEARNER_ID = "d0000002-1111-4111-8111-000000000002";
constexpr std::string_view EMAILED_LEARNER_HANDLE = "actions_emailed";
constexpr std::string_view EMAILED_LEARNER_EMAIL = "actions-emailed@example.org";
constexpr std::string_view ADDRESSLESS_LEARNER_ID = "d0000003-1111-4111-8111-000000000003";
constexpr std::string_view ADDRESSLESS_LEARNER_HANDLE = "actions_addressless";
constexpr std::string_view CLOSED_LEARNER_ID = "d0000005-1111-4111-8111-000000000005";
constexpr std::string_view CLOSED_LEARNER_HANDLE = "actions_close_target";
constexpr std::string_view CLOSED_LEARNER_EMAIL = "actions-close@example.org";
constexpr std::string_view TOMBSTONE_VICTIM_ID = "d0000007-1111-4111-8111-000000000007";
constexpr std::string_view TOMBSTONE_VICTIM_HANDLE = "actions_tombstone_victim";
constexpr std::string_view TOMBSTONE_VICTIM_EMAIL = "actions-tombstone@example.org";
constexpr std::string_view TOMBSTONE_HOLDER_ID = "d0000006-1111-4111-8111-000000000006";
constexpr std::string_view CLOSED_LEVEL_ID = "actions-close-level";
constexpr std::string_view CLOSED_TASK_ID = "actions-close-probe";
constexpr std::string_view INVOKED_BY = "admin_action";

auto skip_without_database() -> void {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
}

auto live_settings() -> cms::SettingsSnapshot {
  auto settings = cms::SettingsSnapshot{1, {}};
  settings.values.emplace("site.registration_requires_email", true);
  return settings;
}

auto acting(std::string_view kind, std::string_view id) -> cms::api::ActingAccount {
  return cms::api::ActingAccount{.kind = std::string{kind}, .id = std::string{id}};
}

auto count_rows(cms::db::connection& database, const auto& statement) -> std::int64_t {
  auto count = std::int64_t{0};
  for (const auto& row : database(statement)) {
    count = static_cast<std::int64_t>(row.row_count);
  }
  return count;
}

auto audit_rows(cms::db::connection& database, std::string_view subject, std::string_view action,
                std::string_view invoked_by) -> std::int64_t {
  const auto one = sqlpp::value(1);
  return count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                  .from(cms::db::auditEvents)
                                  .where(cms::db::auditEvents.subject == std::string{subject} &&
                                         cms::db::auditEvents.action == std::string{action} &&
                                         cms::db::auditEvents.invokedBy ==
                                             std::string{invoked_by}));
}

auto seed_capability(cms::db::connection& database, std::string_view admin_id,
                     std::string_view handle, std::string_view role_id,
                     std::string_view role_name, std::string_view capability) -> void {
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = std::string{admin_id},
      cms::db::adminAccounts.handle = std::string{handle},
      cms::db::adminAccounts.status = std::string{"active"}));
  database(sqlpp::insert_into(cms::db::roles).set(
      cms::db::roles.id = std::string{role_id}, cms::db::roles.name = std::string{role_name}));
  database(sqlpp::insert_into(cms::db::roleCapabilities).set(
      cms::db::roleCapabilities.roleId = std::string{role_id},
      cms::db::roleCapabilities.capability = std::string{capability}));
  database(sqlpp::insert_into(cms::db::adminRoles).set(
      cms::db::adminRoles.adminId = std::string{admin_id},
      cms::db::adminRoles.roleId = std::string{role_id}));
}

auto prepare_writer(cms::db::connection& database) -> void {
  const auto one = sqlpp::value(1);
  const auto seeded = count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                               .from(cms::db::adminAccounts)
                                               .where(cms::db::adminAccounts.id ==
                                                      std::string{WRITER_ID})) > 0;
  if (!seeded) {
    seed_capability(database, WRITER_ID, WRITER_HANDLE, WRITER_ROLE_ID, "actions_writer_role",
                    "user:write");
  }
}

/// The approver exists once, whichever case asks for it first: the fixture is shared by two cases and an
/// unconditional insert would fail the second one with a duplicate key instead of a refusal it tests.
auto prepare_approver(cms::db::connection& database) -> void {
  const auto one = sqlpp::value(1);
  const auto seeded = count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                               .from(cms::db::adminAccounts)
                                               .where(cms::db::adminAccounts.id ==
                                                      std::string{APPROVER_ID})) > 0;
  if (!seeded) {
    seed_capability(database, APPROVER_ID, APPROVER_HANDLE, APPROVER_ROLE_ID,
                    "actions_approver_role", "user:approve");
  }
}

auto seed_pending_learner(cms::db::connection& database, std::string_view learner_id,
                          std::string_view handle, std::string_view email) -> void {
  database(sqlpp::insert_into(cms::db::learnerAccounts).set(
      cms::db::learnerAccounts.id = std::string{learner_id},
      cms::db::learnerAccounts.handle = std::string{handle},
      cms::db::learnerAccounts.email = std::string{email},
      cms::db::learnerAccounts.emailVerifiedAt = cms::db::now_stamp(),
      cms::db::learnerAccounts.status = std::string{"pending"}));
}

}  // namespace

TEST_CASE("an approval needs user:approve and the system may give it",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  prepare_approver(database);
  database(sqlpp::insert_into(cms::db::systemAccounts).set(
      cms::db::systemAccounts.id = std::string{SYSTEM_ID},
      cms::db::systemAccounts.handle = std::string{"system:actions"}));
  seed_pending_learner(database, PENDING_LEARNER_ID, PENDING_LEARNER_HANDLE,
                       PENDING_LEARNER_EMAIL);
  seed_pending_learner(database, SYSTEM_PENDING_ID, SYSTEM_PENDING_HANDLE, SYSTEM_PENDING_EMAIL);

  const auto refused =
      cms::api::approve_learner(database, acting("admin", WRITER_ID), PENDING_LEARNER_ID);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
  CHECK(refused.error().message.find("user:approve") != std::string::npos);

  const auto approved =
      cms::api::approve_learner(database, acting("admin", APPROVER_ID), PENDING_LEARNER_ID);
  REQUIRE(approved.has_value());
  CHECK(audit_rows(database, PENDING_LEARNER_ID, "account.approve", INVOKED_BY) == 1);

  const auto by_system =
      cms::api::approve_learner(database, acting("system", SYSTEM_ID), SYSTEM_PENDING_ID);
  REQUIRE(by_system.has_value());
  CHECK(audit_rows(database, SYSTEM_PENDING_ID, "account.approve", INVOKED_BY) == 1);

  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::learnerAccounts)
                                 .where(cms::db::learnerAccounts.id ==
                                            std::string{SYSTEM_PENDING_ID} &&
                                        cms::db::learnerAccounts.status ==
                                            std::string{"active"})) == 1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::auditEvents)
                                 .where(cms::db::auditEvents.subject ==
                                            std::string{SYSTEM_PENDING_ID} &&
                                        cms::db::auditEvents.actorKind == std::string{"system"} &&
                                        cms::db::auditEvents.systemActorId ==
                                            std::string{SYSTEM_ID})) == 1);
}

TEST_CASE("a verification token needs a learner with an address",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  database(sqlpp::insert_into(cms::db::learnerAccounts).set(
      cms::db::learnerAccounts.id = std::string{EMAILED_LEARNER_ID},
      cms::db::learnerAccounts.handle = std::string{EMAILED_LEARNER_HANDLE},
      cms::db::learnerAccounts.email = std::string{EMAILED_LEARNER_EMAIL},
      cms::db::learnerAccounts.status = std::string{"active"}));
  database(sqlpp::insert_into(cms::db::learnerAccounts).set(
      cms::db::learnerAccounts.id = std::string{ADDRESSLESS_LEARNER_ID},
      cms::db::learnerAccounts.handle = std::string{ADDRESSLESS_LEARNER_HANDLE},
      cms::db::learnerAccounts.status = std::string{"active"}));

  const auto issued = cms::api::issue_verification_for(
      database, live_settings(), acting("admin", WRITER_ID), EMAILED_LEARNER_ID);
  REQUIRE(issued.has_value());
  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::learnerTokens)
                                 .where(cms::db::learnerTokens.learnerId ==
                                        std::string{EMAILED_LEARNER_ID})) == 1);

  const auto refused = cms::api::issue_verification_for(
      database, live_settings(), acting("admin", WRITER_ID), ADDRESSLESS_LEARNER_ID);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::invalid_argument);
  CHECK(refused.error().message.find("email") != std::string::npos);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::learnerTokens)
                                 .where(cms::db::learnerTokens.learnerId ==
                                        std::string{ADDRESSLESS_LEARNER_ID})) == 0);
  CHECK(audit_rows(database, EMAILED_LEARNER_ID, "account.issue_verification", INVOKED_BY) == 1);
}

TEST_CASE("an administrator cannot revoke itself and can revoke another",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = std::string{TARGET_ID},
      cms::db::adminAccounts.handle = std::string{TARGET_HANDLE},
      cms::db::adminAccounts.status = std::string{"active"}));

  const auto self = cms::api::revoke_admin(database, acting("admin", WRITER_ID), WRITER_ID);
  REQUIRE(!self.has_value());
  CHECK(self.error().code == cms::ErrorCode::permission_denied);

  const auto revoked = cms::api::revoke_admin(database, acting("admin", WRITER_ID), TARGET_ID);
  REQUIRE(revoked.has_value());
  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::adminAccounts)
                                 .where(cms::db::adminAccounts.id == std::string{TARGET_ID} &&
                                        cms::db::adminAccounts.status == std::string{"revoked"} &&
                                        cms::db::adminAccounts.revokedAt.is_not_null())) == 1);
  CHECK(audit_rows(database, TARGET_ID, "account.revoke_admin", INVOKED_BY) == 1);
}

TEST_CASE("a role is granted only by an account that holds user:write", "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  prepare_approver(database);

  const auto target = std::string{"a0000009-1111-4111-8111-000000000009"};
  database.execute_text("DELETE FROM admin_accounts WHERE id = $1::uuid", {target});
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = target,
      cms::db::adminAccounts.handle = std::string{"actions_grant_target"},
      cms::db::adminAccounts.status = std::string{"active"}));

  // The approver holds user:approve and not user:write, so the refusal names the capability it lacks —
  // the message an administrator needs is which authority is missing, not which role was attempted.
  const auto refused =
      cms::api::grant_role(database, acting("admin", APPROVER_ID), {.admin_id = target,
                                                                  .role_id = std::string{WRITER_ROLE_ID}});
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
  CHECK(refused.error().message.find("user:write") != std::string::npos);

  const auto granted =
      cms::api::grant_role(database, acting("admin", WRITER_ID), {.admin_id = target,
                                                                  .role_id = std::string{WRITER_ROLE_ID}});
  REQUIRE(granted.has_value());
  CHECK(granted->subject == target);

  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::adminRoles)
                                 .where(cms::db::adminRoles.adminId == target &&
                                        cms::db::adminRoles.roleId ==
                                            std::string{WRITER_ROLE_ID})) == 1);

  // The grant names the administrator who gave it: without that row the trail would say an account holds a
  // role and never say who decided it.
  CHECK(audit_rows(database, target, "account.grant_role", INVOKED_BY) == 1);

  // Granting a role the target already holds writes nothing and says so, rather than failing the page.
  const auto again =
      cms::api::grant_role(database, acting("admin", WRITER_ID), {.admin_id = target,
                                                                  .role_id = std::string{WRITER_ROLE_ID}});
  REQUIRE(again.has_value());
  CHECK(again->detail.find("already") != std::string::npos);
}

TEST_CASE("closing an account removes what identifies it and deletes its submissions",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  prepare_approver(database);

  database.execute_text("DELETE FROM submissions WHERE account_id = $1::uuid",
                        {std::string{CLOSED_LEARNER_ID}});
  database.execute_text("DELETE FROM learner_accounts WHERE id = $1::uuid",
                        {std::string{CLOSED_LEARNER_ID}});
  database.execute_text("DELETE FROM tasks WHERE id = $1", {std::string{CLOSED_TASK_ID}});
  database.execute_text("DELETE FROM levels WHERE id = $1", {std::string{CLOSED_LEVEL_ID}});
  database.execute_text(
      "INSERT INTO levels (id, position, difficulty_min, difficulty_max, icon) "
      "VALUES ($1, 901, 800, 3500, 'close')",
      {std::string{CLOSED_LEVEL_ID}});
  database.execute_text(
      "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms, "
      "memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash) "
      "VALUES ($1, 1, 'draft', 'Close probe', 'โพรบ', 900, 1000, 256, 512, 'token', 'original', 'pending', '', '')",
      {std::string{CLOSED_TASK_ID}});
  database.execute_text(
      "INSERT INTO learner_accounts (id, handle, email, email_verified_at, password_hash, status, level_id) "
      "VALUES ($1, $2, $3, now(), 'hashed', 'active', $4)",
      {std::string{CLOSED_LEARNER_ID}, std::string{CLOSED_LEARNER_HANDLE},
       std::string{CLOSED_LEARNER_EMAIL}, std::string{CLOSED_LEVEL_ID}});
  database.execute_text(
      "INSERT INTO submissions (account_id, task_id, task_version, source, verdict, judged_at) "
      "VALUES ($1, $2, 1, 'print(1)', 'ok', now())",
      {std::string{CLOSED_LEARNER_ID}, std::string{CLOSED_TASK_ID}});

  const auto refused =
      cms::api::close_account(database, acting("admin", APPROVER_ID), CLOSED_LEARNER_ID);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
  CHECK(refused.error().message.find("user:write") != std::string::npos);

  const auto closed =
      cms::api::close_account(database, acting("admin", WRITER_ID), CLOSED_LEARNER_ID);
  REQUIRE(closed.has_value());
  CHECK(closed->subject == CLOSED_LEARNER_ID);

  struct closed_row {
    std::string handle;
    bool has_email{true};
    bool has_verified_at{true};
    bool has_password{true};
    bool has_level{true};
    std::string status;
  };
  const auto one = sqlpp::value(1);
  const auto tombstone = std::string{"closed-"} + std::string{CLOSED_LEARNER_ID};
  auto after = closed_row{};
  for (const auto& row :
       database(sqlpp::select(cms::db::learnerAccounts.handle, cms::db::learnerAccounts.email,
                             cms::db::learnerAccounts.emailVerifiedAt,
                             cms::db::learnerAccounts.passwordHash, cms::db::learnerAccounts.levelId,
                             cms::db::learnerAccounts.status)
                     .from(cms::db::learnerAccounts)
                     .where(cms::db::learnerAccounts.id == std::string{CLOSED_LEARNER_ID}))) {
    after.handle = std::string{row.handle};
    after.has_email = row.email.has_value();
    after.has_verified_at = row.emailVerifiedAt.has_value();
    after.has_password = row.passwordHash.has_value();
    after.has_level = row.levelId.has_value();
    after.status = std::string{row.status};
  }
  CHECK(after.handle == tombstone);
  CHECK(!after.has_email);
  CHECK(!after.has_verified_at);
  CHECK(!after.has_password);
  CHECK(!after.has_level);
  CHECK(after.status == std::string{"closed"});
  CHECK(audit_rows(database, CLOSED_LEARNER_ID, "account.close", INVOKED_BY) == 1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::submissions)
                                 .where(cms::db::submissions.accountId ==
                                        std::string{CLOSED_LEARNER_ID})) == 0);

  const auto again =
      cms::api::close_account(database, acting("admin", WRITER_ID), CLOSED_LEARNER_ID);
  REQUIRE(!again.has_value());
  CHECK(again.error().code == cms::ErrorCode::invalid_argument);
  CHECK(again.error().message.find("already closed") != std::string::npos);

  // An account that does not exist is refused by name, not by an unavailable driver error.
  const auto missing_id = std::string{"00000000-0000-4000-8000-000000000000"};
  const auto missing = cms::api::close_account(database, acting("admin", WRITER_ID), missing_id);
  REQUIRE(!missing.has_value());
  CHECK(missing.error().code == cms::ErrorCode::not_found);
  CHECK(missing.error().message.find("no such learner") != std::string::npos);
  CHECK(missing.error().message.find(missing_id) != std::string::npos);
}

TEST_CASE("a tombstone handle is refused at sign-up and by name at close",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);

  const auto tombstone = std::string{"closed-"} + std::string{TOMBSTONE_VICTIM_ID};
  auto settings = cms::SettingsSnapshot{1, {}};
  settings.values.emplace("site.registration_open", true);
  settings.values.emplace("site.registration_requires_email", false);
  const auto signed_up = cms::api::sign_up(database, settings, "", tombstone);
  REQUIRE(!signed_up.has_value());
  CHECK(signed_up.error().code == cms::ErrorCode::invalid_argument);
  CHECK(signed_up.error().message.find(tombstone) != std::string::npos);

  for (const auto& id : {std::string{TOMBSTONE_VICTIM_ID}, std::string{TOMBSTONE_HOLDER_ID}}) {
    database.execute_text("DELETE FROM learner_accounts WHERE id = $1::uuid", {id});
  }
  database.execute_text(
      "INSERT INTO learner_accounts (id, handle, email, email_verified_at, password_hash, status) "
      "VALUES ($1, $2, $3, now(), 'hashed', 'active')",
      {std::string{TOMBSTONE_VICTIM_ID}, std::string{TOMBSTONE_VICTIM_HANDLE},
       std::string{TOMBSTONE_VICTIM_EMAIL}});
  database.execute_text(
      "INSERT INTO learner_accounts (id, handle, status) VALUES ($1, $2, 'active')",
      {std::string{TOMBSTONE_HOLDER_ID}, tombstone});

  const auto collided =
      cms::api::close_account(database, acting("admin", WRITER_ID), TOMBSTONE_VICTIM_ID);
  REQUIRE(!collided.has_value());
  CHECK(collided.error().code == cms::ErrorCode::invalid_argument);
  CHECK(collided.error().message.find("already taken") != std::string::npos);
  CHECK(collided.error().message.find(tombstone) != std::string::npos);

  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::learnerAccounts)
                                 .where(cms::db::learnerAccounts.id ==
                                            std::string{TOMBSTONE_VICTIM_ID} &&
                                        cms::db::learnerAccounts.handle ==
                                            std::string{TOMBSTONE_VICTIM_HANDLE} &&
                                        cms::db::learnerAccounts.email.is_not_null() &&
                                        cms::db::learnerAccounts.status == std::string{"active"})) == 1);
}

TEST_CASE("approving a generated task writes the approver and refuses the unauthorized and the already approved",
          "[admin_actions][live]") {
  skip_without_database();
  auto database = cms::test::live_database();
  prepare_writer(database);
  prepare_approver(database);

  constexpr std::string_view GENERATED_TASK = "actions-approve-generated";
  constexpr std::string_view PLAIN_TASK = "actions-approve-plain";
  database.execute_text("DELETE FROM tasks WHERE id IN ($1, $2)",
                        {std::string{GENERATED_TASK}, std::string{PLAIN_TASK}});
  database.execute_text(
      "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms, "
      "memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash) "
      "VALUES ($1, 1, 'draft', 'Approve probe', 'probe', 900, 1000, 256, 512, 'token', 'ai', 'pending', '', '')",
      {std::string{GENERATED_TASK}});
  database.execute_text(
      "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms, "
      "memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash) "
      "VALUES ($1, 1, 'draft', 'Plain probe', 'probe', 900, 1000, 256, 512, 'token', 'original', 'pending', '', '')",
      {std::string{PLAIN_TASK}});

  const auto unauthorized = cms::api::approve_task(
      database, acting("admin", WRITER_ID),
      cms::api::ApproveTaskRequest{.task_id = std::string{GENERATED_TASK}, .task_version = 1});
  REQUIRE(!unauthorized.has_value());
  CHECK(unauthorized.error().code == cms::ErrorCode::permission_denied);
  CHECK(unauthorized.error().message.find("user:approve") != std::string::npos);

  const auto plain = cms::api::approve_task(
      database, acting("admin", APPROVER_ID),
      cms::api::ApproveTaskRequest{.task_id = std::string{PLAIN_TASK}, .task_version = 1});
  REQUIRE(!plain.has_value());
  CHECK(plain.error().code == cms::ErrorCode::invalid_argument);
  CHECK(plain.error().message.find("not a generated task") != std::string::npos);

  const auto missing = cms::api::approve_task(
      database, acting("admin", APPROVER_ID),
      cms::api::ApproveTaskRequest{.task_id = std::string{"actions-approve-absent"}, .task_version = 1});
  REQUIRE(!missing.has_value());
  CHECK(missing.error().code == cms::ErrorCode::not_found);

  const auto approved = cms::api::approve_task(
      database, acting("admin", APPROVER_ID),
      cms::api::ApproveTaskRequest{.task_id = std::string{GENERATED_TASK}, .task_version = 1});
  REQUIRE(approved.has_value());
  CHECK(audit_rows(database, GENERATED_TASK, "generation.approve", INVOKED_BY) == 1);

  const auto one = sqlpp::value(1);
  CHECK(count_rows(database, sqlpp::select(sqlpp::count(one).as(row_count))
                                 .from(cms::db::tasks)
                                 .where(cms::db::tasks.id == std::string{GENERATED_TASK} &&
                                        cms::db::tasks.approvedBy == std::string{APPROVER_ID} &&
                                        cms::db::tasks.approvedAt.is_not_null())) == 1);

  const auto again = cms::api::approve_task(
      database, acting("admin", APPROVER_ID),
      cms::api::ApproveTaskRequest{.task_id = std::string{GENERATED_TASK}, .task_version = 1});
  REQUIRE(!again.has_value());
  CHECK(again.error().code == cms::ErrorCode::invalid_argument);
  CHECK(again.error().message.find("already approved") != std::string::npos);
}

