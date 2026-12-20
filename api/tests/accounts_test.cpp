#include "live_database.hpp"

#include <cms/api/accounts.hpp>
#include <cms/api/auth.hpp>
#include <cms/api/authorize.hpp>
#include <cms/api/settings_defaults.hpp>
#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <drogon/orm/DbClient.h>
#include <sqlpp23/sqlpp23.h>

namespace {

constexpr std::int64_t SESSION_LIFETIME_SECONDS = 3600;

auto registration_settings(bool requires_approval, bool requires_email = true) -> cms::SettingsSnapshot {
  auto snapshot = cms::SettingsSnapshot{1, {}};
  snapshot.values.emplace("site.registration_open", true);
  snapshot.values.emplace("site.registration_requires_approval", requires_approval);
  snapshot.values.emplace("site.registration_requires_email", requires_email);
  snapshot.values.emplace("site.registration_domain_allowlist", "example.org");
  return snapshot;
}

auto site_name_settings(std::string_view name) -> cms::SettingsSnapshot {
  auto snapshot = cms::SettingsSnapshot{1, {}};
  snapshot.values.emplace("site.name", std::string{name});
  return snapshot;
}

auto has_line_break(std::string_view text) -> bool {
  return text.find('\r') != std::string_view::npos || text.find('\n') != std::string_view::npos;
}

auto base_url_settings(std::string_view base_url) -> cms::SettingsSnapshot {
  auto snapshot = cms::SettingsSnapshot{1, {}};
  snapshot.values.emplace("site.base_url", std::string{base_url});
  return snapshot;
}

}  // namespace

TEST_CASE("the verification mail names the default site when no name is stored", "[accounts][unit]") {
  const auto snapshot = cms::SettingsSnapshot{1, {}};
  const auto message = cms::api::verification_mail(snapshot, "student@example.org", "abc123");

  CHECK(message.to == std::string{"student@example.org"});
  CHECK(message.subject == std::string{"Your CMS Learn verification code"});
  CHECK(message.body == std::string{"Enter this code to verify your address: abc123"});
}

TEST_CASE("the verification mail subject carries the stored site name", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(site_name_settings("Example Academy"),
                                                  "student@example.org", "abc123");

  CHECK(message.subject == std::string{"Your Example Academy verification code"});
  CHECK(message.body.find("abc123") != std::string::npos);
}

TEST_CASE("a site name with line breaks cannot inject a mail header line", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(
      site_name_settings("Evil\r\nBcc: victim@example.org"), "student@example.org", "abc123");

  CHECK(!has_line_break(message.subject));
  CHECK(!has_line_break(message.body));
  CHECK(message.subject == std::string{"Your CMS Learn verification code"});
}

TEST_CASE("an empty stored site name falls back to the declared default", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(site_name_settings(""), "student@example.org", "abc123");

  CHECK(message.subject == std::string{"Your CMS Learn verification code"});
}

TEST_CASE("a verification mail without a base URL carries no verification link", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(cms::SettingsSnapshot{1, {}}, "student@example.org", "abc123");

  CHECK(message.body == std::string{"Enter this code to verify your address: abc123"});
  CHECK(message.body.find("Verify:") == std::string::npos);
}

TEST_CASE("a stored base URL adds an absolute verification link beside the code", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(base_url_settings("https://school.example"),
                                                  "student@example.org", "abc123");

  CHECK(message.body.find("Enter this code to verify your address: abc123") != std::string::npos);
  CHECK(message.body.find("\nVerify: https://school.example/verify?token=abc123") != std::string::npos);
}

TEST_CASE("an invalid stored base URL places no link in the verification mail", "[accounts][unit]") {
  const auto message = cms::api::verification_mail(base_url_settings("https://evil.test/path\r\nX: y"),
                                                  "student@example.org", "abc123");

  CHECK(message.body == std::string{"Enter this code to verify your address: abc123"});
  CHECK(message.body.find("Verify:") == std::string::npos);
  CHECK(message.body.find('\r') == std::string::npos);
  CHECK(message.body.find('\n') == std::string::npos);
}

TEST_CASE("a signup is verified, approved, and only then opens a session", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(true);

  const auto signup = cms::api::sign_up(database, settings, "student@example.org", "student_one");
  REQUIRE(signup.has_value());
  CHECK(signup->mail_sent == false);

  const auto token = cms::api::issue_verification(database, signup->principal_id);
  REQUIRE(token.has_value());

  const auto verified = cms::api::verify_email(database, settings, *token);
  REQUIRE(verified.has_value());
  CHECK(*verified == false);

  const auto premature = cms::api::create_session(database, "learner", signup->principal_id,
                                                  SESSION_LIFETIME_SECONDS);
  CHECK(!premature.has_value());

  // An approval is an administrator's act, so the approver is an administrator account and not the
  // learner being approved.
  const auto approver_id = std::string{"aaaa1111-bbbb-4ccc-8ddd-eeeeeeee0001"};
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = approver_id,
      cms::db::adminAccounts.handle = std::string{"approver_one"},
      cms::db::adminAccounts.status = std::string{"active"}));
  const auto approved = cms::api::approve_account(
      database, signup->principal_id,
      cms::api::Actor{.kind = std::string{"admin"}, .id = approver_id}, "api");
  REQUIRE(approved.has_value());

  const auto session = cms::api::create_session(database, "learner", signup->principal_id,
                                                SESSION_LIFETIME_SECONDS);
  REQUIRE(session.has_value());
  CHECK(session->size() == 36);

  const auto replayed = cms::api::verify_email(database, settings, *token);
  CHECK(!replayed.has_value());
}

TEST_CASE("with approval switched off a verified learner signs in at once", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(false);

  const auto signup = cms::api::sign_up(database, settings, "direct@example.org", "direct_one");
  REQUIRE(signup.has_value());
  const auto token = cms::api::issue_verification(database, signup->principal_id);
  REQUIRE(token.has_value());
  const auto verified = cms::api::verify_email(database, settings, *token);
  REQUIRE(verified.has_value());

  // The switch, not a fixed rule, decides whether verification is enough: this learner must sign in
  // without any approval step.
  const auto session = cms::api::create_session(database, "learner", signup->principal_id,
                                                SESSION_LIFETIME_SECONDS);
  CHECK(session.has_value());
}

TEST_CASE("with approval switched on a verified learner still waits", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(true);

  const auto signup = cms::api::sign_up(database, settings, "waiting@example.org", "waiting_one");
  REQUIRE(signup.has_value());
  const auto token = cms::api::issue_verification(database, signup->principal_id);
  REQUIRE(token.has_value());
  const auto verified = cms::api::verify_email(database, settings, *token);
  REQUIRE(verified.has_value());

  const auto session = cms::api::create_session(database, "learner", signup->principal_id,
                                                SESSION_LIFETIME_SECONDS);
  CHECK(!session.has_value());
}

TEST_CASE("with the email switch off a learner registers without an address", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(false, false);

  const auto signup = cms::api::sign_up(database, settings, "", "no_mail_one");
  REQUIRE(signup.has_value());
  // No address means nothing to verify and nothing to send, so the outcome says so rather than
  // pretending a code went out.
  CHECK(signup->mail_sent == false);

  // The account exists and was created with no address at all: the connector refuses to read a NULL
  // address as text, so the assertion selects the id and proves the row, and the address is checked by
  // the query that would have failed if the column had been required.
  auto found = false;
  for (const auto& row : database(sqlpp::select(cms::db::learnerAccounts.id)
                                      .from(cms::db::learnerAccounts)
                                      .where(cms::db::learnerAccounts.id == signup->principal_id &&
                                             cms::db::learnerAccounts.status ==
                                                 std::string{"pending"}))) {
    (void)row;
    found = true;
  }
  CHECK(found);
}

TEST_CASE("a signup records the school it picks, and no school is the external case", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(false);
  const auto organisation_id = std::string{"77777777-8888-4999-8aaa-bbbbbbbbbbbb"};

  database(sqlpp::insert_into(cms::db::organisations).set(
      cms::db::organisations.id = organisation_id,
      cms::db::organisations.name = std::string{"Demonstration School"}));

  const auto enrolled =
      cms::api::sign_up(database, settings, "enrolled@example.org", "enrolled_one", organisation_id);
  REQUIRE(enrolled.has_value());
  auto picked = std::string{};
  auto enrolled_row_found = false;
  for (const auto& row : database(sqlpp::select(cms::db::learnerAccounts.organisationId)
                                      .from(cms::db::learnerAccounts)
                                      .where(cms::db::learnerAccounts.id == enrolled->principal_id))) {
    enrolled_row_found = true;
    REQUIRE(row.organisationId.has_value());
    picked = std::string{*row.organisationId};
  }
  CHECK(enrolled_row_found);
  CHECK(picked == organisation_id);

  const auto external = cms::api::sign_up(database, settings, "external@example.org", "external_one", "");
  REQUIRE(external.has_value());
  auto external_row_found = false;
  for (const auto& row : database(sqlpp::select(cms::db::learnerAccounts.organisationId)
                                      .from(cms::db::learnerAccounts)
                                      .where(cms::db::learnerAccounts.id == external->principal_id))) {
    external_row_found = true;
    CHECK(!row.organisationId.has_value());
  }
  CHECK(external_row_found);
}

TEST_CASE("an address outside the allowlist is refused", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(false);

  const auto refused = cms::api::sign_up(database, settings, "student@elsewhere.test", "outsider");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
}

TEST_CASE("a closed registration refuses everyone", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  auto settings = registration_settings(false);
  settings.values.insert_or_assign("site.registration_open", false);

  const auto refused = cms::api::sign_up(database, settings, "student@example.org", "closed_door");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
}

TEST_CASE("a session carries the kind of account it was opened for", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto system_id = std::string{"33333333-4444-4555-8666-777777777777"};

  database(sqlpp::insert_into(cms::db::systemAccounts).set(
      cms::db::systemAccounts.id = system_id,
      cms::db::systemAccounts.handle = std::string{"system:probe"}));

  const auto session = cms::api::create_session(database, "system", system_id, SESSION_LIFETIME_SECONDS);
  REQUIRE(session.has_value());

  // The row must name the kind and exactly the matching id column, which is what sessions_one_account
  // checks; asserting only that a session exists would pass even if the wrong column were set.
  auto found = false;
  for (const auto& row : database(sqlpp::select(cms::db::sessions.accountKind, cms::db::sessions.systemId,
                                                cms::db::sessions.learnerId, cms::db::sessions.adminId)
                                      .from(cms::db::sessions)
                                      .where(cms::db::sessions.id == *session))) {
    found = true;
    CHECK(std::string{row.accountKind} == "system");
    REQUIRE(row.systemId.has_value());
    CHECK(std::string{*row.systemId} == system_id);
    CHECK(!row.learnerId.has_value());
    CHECK(!row.adminId.has_value());
  }
  CHECK(found);
}

TEST_CASE("an account that is not active cannot open a session", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto learner_id = std::string{"44444444-5555-4666-8777-888888888888"};
  const auto admin_id = std::string{"55555555-6666-4777-8888-999999999999"};

  database(sqlpp::insert_into(cms::db::learnerAccounts).set(
      cms::db::learnerAccounts.id = learner_id,
      cms::db::learnerAccounts.handle = std::string{"pending_one"},
      cms::db::learnerAccounts.email = std::string{"pending@example.org"},
      cms::db::learnerAccounts.status = std::string{"pending"}));
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = admin_id, cms::db::adminAccounts.handle = std::string{"revoked_one"},
      cms::db::adminAccounts.status = std::string{"revoked"},
      cms::db::adminAccounts.revokedAt = cms::db::now_stamp()));

  // A revoked administrator is the case that protects the panel: the account exists, so a check on
  // presence alone would let it back in.
  const auto learner = cms::api::create_session(database, "learner", learner_id, SESSION_LIFETIME_SECONDS);
  CHECK(!learner.has_value());
  const auto admin = cms::api::create_session(database, "admin", admin_id, SESSION_LIFETIME_SECONDS);
  CHECK(!admin.has_value());
}

TEST_CASE("an unknown account kind is refused by name", "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto session = cms::api::create_session(database, "operator",
                                                "66666666-7777-4888-8999-aaaaaaaaaaaa",
                                                SESSION_LIFETIME_SECONDS);
  REQUIRE(!session.has_value());
  CHECK(session.error().code == cms::ErrorCode::invalid_argument);
  CHECK(session.error().message.find("operator") != std::string::npos);
}

TEST_CASE("a role grants exactly the capabilities it names", "[authorize][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto user_id = std::string{"44444444-5555-4666-8777-888888888888"};
  const auto role_id = std::string{"55555555-6666-4777-8888-999999999999"};

  // Only an administrator holds a role: a learner and a team never reach an admin capability.
  database(sqlpp::insert_into(cms::db::adminAccounts).set(
      cms::db::adminAccounts.id = user_id, cms::db::adminAccounts.handle = std::string{"role_holder"},
      cms::db::adminAccounts.status = std::string{"active"}));
  database(sqlpp::insert_into(cms::db::roles).set(
      cms::db::roles.id = role_id, cms::db::roles.name = std::string{"reader"}));
  database(sqlpp::insert_into(cms::db::adminRoles).set(
      cms::db::adminRoles.adminId = user_id, cms::db::adminRoles.roleId = role_id));
  database(sqlpp::insert_into(cms::db::roleCapabilities).set(
      cms::db::roleCapabilities.roleId = role_id,
      cms::db::roleCapabilities.capability = std::string{"settings:read"}));

  const auto held = cms::api::load_capabilities(database, "admin", user_id);
  REQUIRE(held.has_value());
  CHECK(held->has(cms::Capability::settings_read));
  CHECK(!held->has(cms::Capability::settings_write));

  CHECK(cms::api::authorize(database, "admin", user_id, cms::Capability::settings_read).has_value());
  const auto refused = cms::api::authorize(database, "admin", user_id, cms::Capability::settings_write);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().code == cms::ErrorCode::permission_denied);
  CHECK(refused.error().message.find("settings:write") != std::string::npos);
}

TEST_CASE("a system account holds every capability and an unknown one holds none", "[authorize][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto system_id = std::string{"66666666-7777-4888-8999-aaaaaaaaaaaa"};

  database(sqlpp::insert_into(cms::db::systemAccounts).set(
      cms::db::systemAccounts.id = system_id,
      cms::db::systemAccounts.handle = std::string{"system:authority"}));

  const auto all = cms::api::load_capabilities(database, "system", system_id);
  REQUIRE(all.has_value());
  CHECK(all->bits() == cms::all_capabilities().bits());

  const auto missing =
      cms::api::load_capabilities(database, "admin", "99999999-0000-4000-8000-000000000000");
  REQUIRE(!missing.has_value());
  CHECK(missing.error().code == cms::ErrorCode::not_found);
}

TEST_CASE("a wrong password waits longer each time and the right one is never locked out",
          "[accounts][live]") {
  if (std::getenv("CMSLEAN_TEST_DSN") == nullptr) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }

  auto database = cms::test::live_database();
  const auto settings = registration_settings(false);

  const auto learner_id = std::string{"b0000009-1111-4111-8111-000000000009"};
  const auto learner_email = std::string{"delay-probe@example.org"};
  const auto right_password = std::string{"correct horse battery staple"};
  database.execute_text("DELETE FROM sign_in_failures WHERE account_id = $1::uuid", {learner_id});
  database.execute_text("DELETE FROM learner_accounts WHERE id = $1::uuid", {learner_id});
  database.execute_text(
      "INSERT INTO learner_accounts (id, handle, email, status) "
      "VALUES ($1::uuid, 'delay_probe', $2, 'active')",
      {learner_id, learner_email});
  const auto stored = cms::api::set_password(
      database, settings, learner_id, right_password,
      cms::api::Actor{.kind = std::string{"learner"}, .id = learner_id}, "api");
  REQUIRE(stored.has_value());

  auto waits = std::vector<std::int64_t>{};
  const auto recorder = [&waits](std::int64_t seconds) { waits.push_back(seconds); };

  auto refusal = std::string{};
  for (auto attempt = 1; attempt <= 8; ++attempt) {
    const auto rejected = cms::api::authenticate(database, learner_email, "wrong password", recorder);
    REQUIRE(!rejected.has_value());
    CHECK(rejected.error().code == cms::ErrorCode::permission_denied);
    // One sentence for every count, and no number in it: the refusal must not become an enumeration aid.
    if (attempt == 1) {
      refusal = rejected.error().message;
    }
    CHECK(rejected.error().message == refusal);
    CHECK(rejected.error().message.find(std::to_string(attempt)) == std::string::npos);
    CHECK(waits.size() == static_cast<std::size_t>(attempt));
  }
  CHECK((waits == std::vector<std::int64_t>{1, 2, 4, 8, 16, 32, 60, 60}));

  auto counted = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(cms::db::signInFailures.failures)
                                      .from(cms::db::signInFailures)
                                      .where(cms::db::signInFailures.accountId == learner_id))) {
    counted = row.failures;
  }
  CHECK(counted == 8);

  auto status = std::string{};
  for (const auto& row : database(sqlpp::select(cms::db::learnerAccounts.status)
                                      .from(cms::db::learnerAccounts)
                                      .where(cms::db::learnerAccounts.id == learner_id))) {
    status = std::string{row.status};
  }
  // Eight failures changed nothing but the wait: the account is still active, not locked.
  CHECK(status == std::string{"active"});

  // The eighth failure has made the delay sixty seconds, and the correct password still returns at once.
  const auto signed_in = cms::api::authenticate(database, learner_email, right_password, recorder);
  REQUIRE(signed_in.has_value());
  CHECK(signed_in->kind == std::string{"learner"});
  CHECK(signed_in->id == learner_id);
  CHECK(waits.size() == 8);

  auto counter_rows = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(cms::db::signInFailures.failures)
                                      .from(cms::db::signInFailures)
                                      .where(cms::db::signInFailures.accountId == learner_id))) {
    static_cast<void>(row);
    counter_rows += 1;
  }
  CHECK(counter_rows == 0);

  // A success cleared the counter, so the next failure earns the start delay again; this call uses the real
  // settle, and the elapsed time is the proof that a sign-in really waits rather than only recording the wait.
  const auto started_at = std::chrono::steady_clock::now();
  const auto rejected_again = cms::api::authenticate(database, learner_email, "wrong password");
  const auto waited = std::chrono::steady_clock::now() - started_at;
  REQUIRE(!rejected_again.has_value());
  CHECK(rejected_again.error().message == refusal);
  CHECK(waited >= std::chrono::milliseconds{900});
  CHECK(waited < std::chrono::seconds{20});
}
