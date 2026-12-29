#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <cms/api/actor.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// @brief Who is acting. A surface produces this; no request may carry it (ADR 0019).
using ActingAccount = Actor;

/// @brief What one action produced.
struct ActionOutcome {
  std::string subject;  // the account or object the action touched
  std::string detail;   // one line a caller may show
};

/// @brief The fields the administrator's Create learner page collects.
struct CreateLearnerRequest {
  std::string handle;
  std::string email;     // empty is allowed only when site.registration_requires_email is false
  std::string level_id;  // empty means no level chosen
  std::string password;  // empty means the account is created with no credential yet
};

/// @brief The fields the administrator's Create administrator page collects.
struct CreateAdminRequest {
  std::string handle;
  std::vector<std::string> role_ids;
  std::string password;  // empty means no credential yet
};

/// @brief Creates an active learner account on an administrator's vouch.
///
/// @param database The connection; the caller owns the transaction.
/// @param settings The snapshot the e-mail rule is read from.
/// @param actor The account acting, produced by the surface.
/// @param request The fields the page collected.
/// @return The new account's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> create_learner(db::connection& database,
                                                   const SettingsSnapshot& settings,
                                                   const ActingAccount& actor,
                                                   const CreateLearnerRequest& request);

/// @brief What a teacher asked to have drafted: the task it belongs to, and the brief in their own words.
struct CreateGenerationJobRequest {
  std::string task_id;
  std::int64_t task_version{0};
  std::string brief;
};

/// @brief Writes a generation job in the only state a row may be created in, for an account allowed to generate.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The task the draft belongs to and the brief.
/// @return The new job's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> create_generation_job(db::connection& database,
                                                          const ActingAccount& actor,
                                                          const CreateGenerationJobRequest& request);

/// @brief One publish request: the task, its version, and the job whose record carries what was derived.
struct PublishTaskRequest {
  std::string task_id;
  std::int64_t task_version{0};
  std::int64_t job_id{0};
};

/// @brief Publishes a certified generation into its task, for an account allowed to publish.
///
/// The work is the publish step's; this only reads the request, holds the capability, and records the act.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The task and the job it was generated from.
/// @return The task's id and one line a caller may show.
/// @param settings The snapshot the approval mode is read from.
[[nodiscard]] Result<ActionOutcome> publish_task(db::connection& database, const SettingsSnapshot& settings,
                                                  const ActingAccount& actor,
                                                  const PublishTaskRequest& request);

/// @brief One approval request: the generated task and the version an administrator approves for publishing.
struct ApproveTaskRequest {
  std::string task_id;
  std::int64_t task_version{0};
};

/// @brief Records an administrator's approval of a generated task, for an account holding `user:approve`.
///
/// Only a generated task (`origin = 'ai'`) needs approval; approving any other, or one already approved, is refused
/// by name. The approver and the moment are written on the row together (ADR 0073), and the act is audited.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The generated task and its version.
/// @return The task's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> approve_task(db::connection& database, const ActingAccount& actor,
                                                  const ApproveTaskRequest& request);

/// @brief Creates an active administrator account and grants the roles the actor holds.
///
/// @param database The connection; the caller owns the transaction.
/// @param settings The snapshot the password policy is read from.
/// @param actor The account acting, produced by the surface.
/// @param request The fields the page collected.
/// @return The new account's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> create_admin(db::connection& database,
                                                 const SettingsSnapshot& settings,
                                                 const ActingAccount& actor,
                                                 const CreateAdminRequest& request);

/// @brief The school name the administrator's Add school form collects.
struct CreateOrganisationRequest {
  std::string name;
};

/// @brief Adds a school to the list the signup form offers.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The name the page collected.
/// @return The new school's id and one line a caller may show.
///
/// The acting account must hold `user:write`. An empty name is refused by name, and so is a name already
/// in the list: a row is the choice a learner picks, so two rows for one school would offer the same place
/// twice.
[[nodiscard]] Result<ActionOutcome> create_organisation(db::connection& database,
                                                        const ActingAccount& actor,
                                                        const CreateOrganisationRequest& request);

/// @brief Moves a verified learner account to active.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param learner_id The learner being approved.
/// @return The approved account's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> approve_learner(db::connection& database,
                                                    const ActingAccount& actor,
                                                    std::string_view learner_id);

/// @brief Issues a fresh verification token for a learner that has an address.
///
/// @param database The connection; the caller owns the transaction.
/// @param settings Carried for the surface; no rule in this action reads a setting.
/// @param actor The account acting, produced by the surface.
/// @param learner_id The learner the token belongs to.
/// @return The learner's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> issue_verification_for(db::connection& database,
                                                           const SettingsSnapshot& settings,
                                                           const ActingAccount& actor,
                                                           std::string_view learner_id);

/// @brief The administrator and the role the Grant role page collected.
struct GrantRoleRequest {
  std::string admin_id;
  std::string role_id;
};

/// @brief Grants one role to one administrator.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The administrator receiving the role, and the role itself.
/// @return The administrator's id and one line a caller may show.
///
/// The acting account must hold `user:write`; a refusal names that capability, because an administrator who
/// cannot grant anything needs to know which authority is missing, not which role was attempted. Granting a
/// role the target already holds writes nothing, and the outcome says so.
[[nodiscard]] Result<ActionOutcome> grant_role(db::connection& database, const ActingAccount& actor,
                                               const GrantRoleRequest& request);

/// @brief Revokes an administrator account other than the actor itself.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param admin_id The administrator being revoked.
/// @return The revoked account's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> revoke_admin(db::connection& database,
                                                 const ActingAccount& actor,
                                                 std::string_view admin_id);

/// @brief Closes a learner account by removing what identifies it, and keeps the submissions.
///
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param learner_id The learner being closed.
/// @return The closed account's id and one line a caller may show.
///
/// The acting account must hold `user:write`, and a refusal names that capability. The handle becomes a
/// tombstone built from the account's own id, the e-mail, the verified moment, the password hash and the
/// level are cleared, and the status becomes `closed`; the submissions stay attached to the account,
/// because they are the record a school may still need to show. Closing an account that is already
/// closed is refused by name rather than reported as a success. `sign_up` refuses any handle beginning
/// with `closed-`, so a learner cannot register a tombstone; a row that holds this account's tombstone
/// anyway — created by the admin path, by a fixture, or by hand — makes the close refuse by name, naming
/// the taken handle, and leaves the account open with every fact it had. The unique constraint on the
/// handle therefore guards only the instant between that check and the update.
[[nodiscard]] Result<ActionOutcome> close_account(db::connection& database,
                                                  const ActingAccount& actor,
                                                  std::string_view learner_id);

/// @brief The fields the administrator's Create classroom page collects.
struct CreateClassroomRequest {
  std::string name;
};

/// @brief Who a classroom admits, and in which role.
struct AdmitMemberRequest {
  std::string classroom_id;
  std::string member_kind;  // "learner" or "admin"
  std::string member_id;
  std::string role;         // "learner" or "teacher"; owner is handed on, never admitted
};

/// @brief Creates a classroom and makes its creator the owner (ADR 0068).
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The name the page collected.
/// @return The new classroom's id and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> create_classroom(db::connection& database, const ActingAccount& actor,
                                                     const CreateClassroomRequest& request);

/// @brief Adds one account to a classroom in the role the request names.
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param request The classroom, the account and the role.
/// @return The membership and one line a caller may show.
[[nodiscard]] Result<ActionOutcome> admit_member(db::connection& database, const ActingAccount& actor,
                                                 const AdmitMemberRequest& request);
/// @brief Who a classroom hands ownership to.
struct HandOnClassroomRequest {
  std::string classroom_id;
  std::string new_owner_id;  // an administrator already admitted as a teacher here
};

/// @brief Hands ownership to a teacher who is already a member (ADR 0068).
/// @param database The connection; the caller owns the transaction, and a refusal rolls it back.
/// @param actor The account acting, produced by the surface.
/// @param request The classroom and the administrator taking it over.
/// @return One line a caller may show.
[[nodiscard]] Result<ActionOutcome> hand_on_classroom(db::connection& database, const ActingAccount& actor,
                                                      const HandOnClassroomRequest& request);

/// @brief Removes the actor's own membership, refusing when it is the classroom's last owner.
/// @param database The connection; the caller owns the transaction.
/// @param actor The account acting, produced by the surface.
/// @param classroom_id The classroom the actor leaves.
/// @return One line a caller may show.
[[nodiscard]] Result<ActionOutcome> leave_classroom(db::connection& database, const ActingAccount& actor,
                                                    std::string_view classroom_id);
}  // namespace cms::api
