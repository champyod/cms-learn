#include <cms/api/auth.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <thread>

#include <sodium.h>
#include <sqlpp23/sqlpp23.h>

#include <cms/api/audit.hpp>
#include <cms/api/settings_defaults.hpp>
#include <cms/db/tables.hpp>

namespace cms::api {
namespace {

constexpr std::string_view ACTIVE_STATUS = "active";
constexpr std::string_view ACTION_PASSWORD = "account.password";
constexpr std::int64_t BYTES_PER_KIB = 1024;
constexpr std::string_view LEARNER_KIND = "learner";
constexpr std::string_view ADMIN_KIND = "admin";

auto random_generator_ready() -> bool {
  static const auto ready = sodium_init() >= 0;
  return ready;
}

/// The one refusal an unknown address and a wrong password share, so neither can be told from the other.
auto credentials_refused() -> Error {
  return Error::make(ErrorCode::permission_denied, "the email or password is wrong");
}

/// Iterations and memory come from the catalogue so a host can raise the cost; the defaults are declared in
/// settings_defaults.hpp, so an absent row still hashes at the declared parameters.
auto hash_password(std::string_view password, const SettingsSnapshot& settings)
    -> Result<std::string> {
  if (!random_generator_ready()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium did not initialise"));
  }
  const auto iterations = setting_int(settings, "identity.argon2_iterations");
  const auto memory_kib = setting_int(settings, "identity.argon2_memory_kib");
  if (iterations <= 0 || memory_kib <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "identity.argon2_iterations and identity.argon2_memory_kib must be positive"));
  }
  auto hash = std::array<char, crypto_pwhash_STRBYTES>{};
  const auto failed =
      crypto_pwhash_str(hash.data(), password.data(),
                        static_cast<unsigned long long>(password.size()),
                        static_cast<unsigned long long>(iterations),
                        static_cast<std::size_t>(memory_kib) * BYTES_PER_KIB) != 0;
  if (failed) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "the password could not be hashed"));
  }
  return std::string{hash.data()};
}

auto stored_hash_check(const std::string& hash, std::string_view password) -> bool {
  return crypto_pwhash_str_verify(hash.c_str(), password.data(), password.size()) == 0;
}

struct AccountRow {
  std::string account_id;
  std::string status;
  std::string hash;
};

auto learner_row(db::connection& database, std::string_view email) -> AccountRow {
  auto row = AccountRow{};
  for (const auto& selected : database(sqlpp::select(db::learnerAccounts.id,
                                                      db::learnerAccounts.status,
                                                      db::learnerAccounts.passwordHash)
                                           .from(db::learnerAccounts)
                                           .where(db::learnerAccounts.email == std::string{email}))) {
    row.account_id = std::string{selected.id};
    row.status = std::string{selected.status};
    // Copied out of the row: the connector's buffers do not outlive the loop.
    row.hash = selected.passwordHash.has_value() ? std::string{*selected.passwordHash} : std::string{};
  }
  return row;
}

/// The counter row for one account, which is what the delay after a rejection is read from.
auto failure_count(db::connection& database, std::string_view kind, std::string_view account_id)
    -> std::int64_t {
  auto counted = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(db::signInFailures.failures)
                                      .from(db::signInFailures)
                                      .where(db::signInFailures.accountKind == std::string{kind} &&
                                             db::signInFailures.accountId == std::string{account_id}))) {
    counted = row.failures;
  }
  return counted;
}

/// Records one more failure and returns the count including it, or why the count could not be kept.
auto record_failure(db::connection& database, std::string_view kind, std::string_view account_id)
    -> Result<std::int64_t> {
  try {
    const auto counted = failure_count(database, kind, account_id) + 1;
    const auto stamp = db::now_stamp();
    if (counted == 1) {
      database(sqlpp::insert_into(db::signInFailures).set(
          db::signInFailures.accountKind = std::string{kind},
          db::signInFailures.accountId = std::string{account_id},
          db::signInFailures.failures = counted, db::signInFailures.lastFailedAt = stamp));
    } else {
      database(sqlpp::update(db::signInFailures)
                   .set(db::signInFailures.failures = counted,
                        db::signInFailures.lastFailedAt = stamp)
                   .where(db::signInFailures.accountKind == std::string{kind} &&
                          db::signInFailures.accountId == std::string{account_id}));
    }
    return counted;
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
}

auto clear_failures(db::connection& database, std::string_view kind, std::string_view account_id)
    -> Result<void> {
  try {
    database(sqlpp::delete_from(db::signInFailures)
                 .where(db::signInFailures.accountKind == std::string{kind} &&
                        db::signInFailures.accountId == std::string{account_id}));
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return {};
}

auto admin_row(db::connection& database, std::string_view handle) -> AccountRow {
  auto row = AccountRow{};
  for (const auto& selected : database(sqlpp::select(db::adminAccounts.id,
                                                     db::adminAccounts.status,
                                                     db::adminAccounts.passwordHash)
                                          .from(db::adminAccounts)
                                          .where(db::adminAccounts.handle == std::string{handle}))) {
    row.account_id = std::string{selected.id};
    row.status = std::string{selected.status};
    row.hash = selected.passwordHash.has_value() ? std::string{*selected.passwordHash} : std::string{};
  }
  return row;
}

}  // namespace

auto sign_in_delay_seconds(std::int64_t failures) -> std::int64_t {
  if (failures <= 0) {
    return 0;
  }
  auto delay = SIGN_IN_DELAY_START_SECONDS;
  for (auto counted = std::int64_t{1}; counted < failures && delay < SIGN_IN_DELAY_CAP_SECONDS;
       ++counted) {
    delay *= 2;
  }
  return delay < SIGN_IN_DELAY_CAP_SECONDS ? delay : SIGN_IN_DELAY_CAP_SECONDS;
}

auto sleep_for_seconds(std::int64_t seconds) -> void {
  if (seconds <= 0) {
    return;
  }
  std::this_thread::sleep_for(std::chrono::seconds{seconds});
}

auto validate_password(const SettingsSnapshot& settings, std::string_view password)
    -> Result<void> {
  const auto minimum = setting_int(settings, "identity.password_min_length");
  if (minimum <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "identity.password_min_length must be positive"));
  }
  if (static_cast<std::int64_t>(password.size()) < minimum) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "the password must be at least " +
                                                     std::to_string(minimum) + " characters"));
  }
  return {};
}

auto set_password(db::connection& database, const SettingsSnapshot& settings,
                  std::string_view principal_id, std::string_view password, const Actor& actor,
                  std::string_view invoked_by) -> Result<void> {
  const auto valid = validate_password(settings, password);
  if (!valid) {
    return valid;
  }
  const auto hash = hash_password(password, settings);
  if (!hash) {
    return std::unexpected(hash.error());
  }
  try {
    const auto learner_changed =
        database(sqlpp::update(db::learnerAccounts)
                     .set(db::learnerAccounts.passwordHash = *hash)
                     .where(db::learnerAccounts.id == std::string{principal_id}));
    if (learner_changed == 0) {
      const auto admin_changed =
          database(sqlpp::update(db::adminAccounts)
                       .set(db::adminAccounts.passwordHash = *hash)
                       .where(db::adminAccounts.id == std::string{principal_id}));
      if (admin_changed == 0) {
        return std::unexpected(
            Error::make(ErrorCode::not_found, "no account called " + std::string{principal_id}));
      }
    }
    record_audit(database, actor.kind, actor.id, invoked_by, ACTION_PASSWORD, principal_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return {};
}

auto authenticate(db::connection& database, std::string_view identifier, std::string_view password,
                  const SignInSettle& settle) -> Result<Account> {
  if (identifier.empty() || password.empty()) {
    return std::unexpected(credentials_refused());
  }
  if (!random_generator_ready()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium did not initialise"));
  }

  auto row = AccountRow{};
  auto kind = std::string_view{};
  try {
    row = learner_row(database, identifier);
    if (!row.account_id.empty()) {
      kind = LEARNER_KIND;
    } else {
      row = admin_row(database, identifier);
      kind = ADMIN_KIND;
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }

  if (row.account_id.empty() || row.hash.empty()) {
    return std::unexpected(credentials_refused());
  }
  if (!stored_hash_check(row.hash, password)) {
    // A count that cannot be written and a callback that throws are both best effort: neither may
    // change the refusal, and the callback's own message must not reach a public form.
    const auto counted = record_failure(database, kind, row.account_id);
    if (counted) {
      try {
        settle(sign_in_delay_seconds(*counted));
      } catch (const std::exception& error) {
        static_cast<void>(error);
        return std::unexpected(credentials_refused());
      }
    }
    return std::unexpected(credentials_refused());
  }
  if (row.status != ACTIVE_STATUS) {
    return std::unexpected(credentials_refused());
  }
  // A stale counter delays only the account it belongs to, which is cheaper than refusing a sign-in
  // the password proved, so the counter's own failure is not the sign-in's answer.
  [[maybe_unused]] const auto cleared = clear_failures(database, kind, row.account_id);
  return Account{.kind = std::string{kind}, .id = row.account_id};
}

auto end_session(db::connection& database, std::string_view session_id) -> Result<void> {
  if (session_id.empty()) {
    return {};
  }
  try {
    database(sqlpp::update(db::sessions)
                 .set(db::sessions.revokedAt = db::now_stamp())
                 .where(db::sessions.id == std::string{session_id} &&
                        db::sessions.revokedAt.is_null()));
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return {};
}

}  // namespace cms::api
