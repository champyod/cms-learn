#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <cms/api/actor.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// The wait after the first failed sign-in; each further failure for the same account doubles it.
constexpr std::int64_t SIGN_IN_DELAY_START_SECONDS = 1;
/// The wait stops growing here. A wrong password is only ever slowed, never refused, so there is no lock.
constexpr std::int64_t SIGN_IN_DELAY_CAP_SECONDS = 60;

/// @brief How long a failed sign-in waits after @p failures in a row: min(2^(failures-1), cap).
///
/// The count includes the failure just recorded, so the first failure returns the start delay and the ladder
/// reads 1, 2, 4, 8, 16, 32, 60, 60 … — sixty reached at the seventh failure and held.
[[nodiscard]] auto sign_in_delay_seconds(std::int64_t failures) -> std::int64_t;

/// @brief The wait a sign-in applies; the default sleeps, and a case records the seconds instead.
using SignInSettle = std::function<void(std::int64_t seconds)>;

/// @brief The settle a real sign-in uses: sleeps for the whole delay.
auto sleep_for_seconds(std::int64_t seconds) -> void;

/// @brief Whether @p password satisfies the site's declared minimum length.
///
/// @param settings The snapshot the policy is read from.
/// @param password The candidate, which is never stored or echoed by this function.
/// @return Success, or the reason the password is refused.
[[nodiscard]] Result<void> validate_password(const SettingsSnapshot& settings,
                                             std::string_view password);

/// @brief Hashes @p password and stores it on the account.
///
/// @param database The connection; the caller owns the transaction.
/// @param settings The snapshot the hashing parameters are read from.
/// @param principal_id The account the password belongs to.
/// @param password The candidate, hashed before it is stored.
/// @param actor The account the change is attributed to.
/// @param invoked_by How it was invoked — the surface, not the actor.
/// @return Success, or the reason the account could not be updated.
///
/// The password itself never reaches a log, an audit row or a response: the hash is the only value written,
/// and the audit row names the actor who made the change.
[[nodiscard]] Result<void> set_password(db::connection& database, const SettingsSnapshot& settings,
                                        std::string_view principal_id, std::string_view password,
                                        const Actor& actor, std::string_view invoked_by);

/// @brief An authenticated account: which table its id names, and the id itself.
///
/// The kind travels with the id because two ids from two tables are indistinguishable and every audit row
/// has to name its kind.
struct Account {
  std::string kind;
  std::string id;

  /// @brief True when no account was resolved, which is what an absent cookie yields.
  [[nodiscard]] auto empty() const -> bool { return kind.empty() && id.empty(); }
};

/// @brief Resolves an identifier and password to the account they belong to.
///
/// @param identifier A learner's email or an administrator's handle; the learner table is tried first.
/// @param settle Called with the wait a rejection earns; the default sleeps for it, a case records it.
/// @return The account, or a permission_denied error. An unknown identifier, a wrong password and an
/// inactive account give the same error, so the route cannot be used to learn which accounts exist or
/// what state they are in.
///
/// A wrong password records one failure against the account (the table is keyed by kind and id) and waits
/// min(2^(n-1), cap) seconds before the same refusal is returned; a successful sign-in clears the row, so a
/// correct password is never delayed by someone else's guesses and the account is never locked. An unknown
/// identifier has no account to key, so it is refused immediately.
[[nodiscard]] Result<Account> authenticate(db::connection& database, std::string_view identifier,
                                           std::string_view password,
                                           const SignInSettle& settle = sleep_for_seconds);

/// @brief Revokes the session named by @p session_id, ending it for every later request.
[[nodiscard]] Result<void> end_session(db::connection& database, std::string_view session_id);

}  // namespace cms::api
