#include <cms/api/admin_actions.hpp>

#include <cms/api/task_publish.hpp>

#include <cms/api/approval.hpp>

#include "admin_action_state.hpp"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <sqlpp23/sqlpp23.h>

#include <cms/api/accounts.hpp>
#include <cms/api/audit.hpp>
#include <cms/api/auth.hpp>
#include <cms/api/authorize.hpp>
#include <cms/api/classroom.hpp>
#include <cms/api/settings_defaults.hpp>
#include <cms/api/uuid.hpp>
#include <cms/capability.hpp>
#include <cms/classroom.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/task_predicate.hpp>

namespace cms::api {
namespace {

constexpr std::string_view INVOKED_BY = "admin_action";

constexpr std::string_view STATUS_ACTIVE = "active";
constexpr std::string_view ADMIN_STATUS_REVOKED = "revoked";

constexpr std::string_view REQUIRES_EMAIL_KEY = "site.registration_requires_email";

constexpr std::string_view STATE_QUEUED = "queued";

SQLPP_CREATE_NAME_TAG(job_id);
using new_job_row = ::sqlpp::result_row_t<::sqlpp::field_spec_t<job_id_t::_sqlpp_name_tag, ::sqlpp::integral>>;

/// The identity is generated, so the id comes back from the insert rather than being chosen by the caller.
constexpr std::string_view INSERT_JOB = R"(
INSERT INTO generation_jobs (task_id, task_version, brief) VALUES ($1, $2, $3) RETURNING id AS job_id
)";

/// The unique name is what refuses a duplicate; a zero row count is that refusal, not a failed write.
constexpr std::string_view INSERT_ORGANISATION = R"(
INSERT INTO organisations (id, name) VALUES ($1::uuid, $2)
ON CONFLICT (name) DO NOTHING
)";

constexpr std::string_view ACTION_CREATE_LEARNER = "account.create_learner";
constexpr std::string_view ACTION_CREATE_ADMIN = "account.create_admin";
constexpr std::string_view ACTION_CREATE_ORGANISATION = "organisation.create";
constexpr std::string_view ACTION_ISSUE_VERIFICATION = "account.issue_verification";
constexpr std::string_view ACTION_REVOKE_ADMIN = "account.revoke_admin";
constexpr std::string_view ACTION_GRANT_ROLE = "account.grant_role";
constexpr std::string_view ACTION_CLOSE_ACCOUNT = "account.close";
constexpr std::string_view ACTION_CREATE_GENERATION_JOB = "generation.create_job";
constexpr std::string_view ACTION_PUBLISH_TASK = "generation.publish";
constexpr std::string_view ACTION_APPROVE_TASK = "generation.approve";
/// A classroom's name is unique per creator; a zero row count is that refusal, not a failed write.
constexpr std::string_view INSERT_CLASSROOM = R"(
INSERT INTO classrooms (id, name, created_by) VALUES ($1::uuid, $2, $3::uuid)
ON CONFLICT (created_by, name) DO NOTHING
)";

/// One actor per row: the CASE sets the column the kind names and leaves the other empty.
constexpr std::string_view INSERT_CLASSROOM_MEMBER = R"(
INSERT INTO classroom_members (classroom_id, learner_id, admin_id, role)
VALUES ($1::uuid,
        CASE WHEN $2 = 'learner' THEN $3::uuid END,
        CASE WHEN $2 = 'admin' THEN $3::uuid END,
        $4::classroom_role)
ON CONFLICT DO NOTHING
)";

constexpr std::string_view ACTION_CREATE_CLASSROOM = "classroom.create";
constexpr std::string_view ACTION_ADMIT_MEMBER = "classroom.admit";


auto insert_learner(db::connection& database, const std::string& learner_id,
                    const CreateLearnerRequest& request) -> void {
  auto level = std::optional<std::string>{};
  if (!request.level_id.empty()) {
    level = request.level_id;
  }
  if (request.email.empty()) {
    database(sqlpp::insert_into(db::learnerAccounts).set(
        db::learnerAccounts.id = learner_id, db::learnerAccounts.handle = request.handle,
        db::learnerAccounts.status = std::string{STATUS_ACTIVE},
        db::learnerAccounts.levelId = level));
    return;
  }
  database(sqlpp::insert_into(db::learnerAccounts).set(
      db::learnerAccounts.id = learner_id, db::learnerAccounts.handle = request.handle,
      db::learnerAccounts.email = request.email,
      db::learnerAccounts.status = std::string{STATUS_ACTIVE},
      db::learnerAccounts.levelId = level));
}

auto grant_admin_role(db::connection& database, const Actor& actor, const std::string& admin_id,
                      const std::string& role_id) -> void {
  if (detail::is_admin_actor(actor)) {
    // admin_roles.granted_by references admin_accounts, so the system account cannot be named there.
    database(sqlpp::insert_into(db::adminRoles).set(
        db::adminRoles.adminId = admin_id, db::adminRoles.roleId = role_id,
        db::adminRoles.grantedBy = std::optional<std::string>{actor.id}));
    return;
  }
  database(sqlpp::insert_into(db::adminRoles).set(db::adminRoles.adminId = admin_id,
                                                  db::adminRoles.roleId = role_id));
}

}  // namespace

auto create_learner(db::connection& database, const SettingsSnapshot& settings,
                    const ActingAccount& actor, const CreateLearnerRequest& request)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (request.email.empty() && setting_bool(settings, REQUIRES_EMAIL_KEY)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "site.registration_requires_email is on, so a new learner needs an email address"));
  }

  const auto learner_id = uuid_v4();
  try {
    insert_learner(database, learner_id, request);
    if (!request.password.empty()) {
      const auto stored =
          set_password(database, settings, learner_id, request.password, actor, INVOKED_BY);
      if (!stored) {
        return std::unexpected(stored.error());
      }
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CREATE_LEARNER, learner_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = learner_id,
                       .detail = "created the learner account " + request.handle};
}

auto create_generation_job(db::connection& database, const ActingAccount& actor,
                           const CreateGenerationJobRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::generation_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (request.task_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a generation job needs the task it drafts"));
  }
  if (request.brief.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "a generation job needs a brief: the leak checks compare the statement against what was asked for"));
  }
  if (request.task_version < 1) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a generation job needs a task version of one or more"));
  }
  try {
    auto job = std::string{};
    for (const auto& row : ::sqlpp::result_t<db::result, new_job_row>{database.query_text(
             std::string{INSERT_JOB}, {request.task_id, request.task_version, request.brief})}) {
      job = std::to_string(row.job_id);
    }
    if (job.empty()) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the job was written and its id could not be read back"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CREATE_GENERATION_JOB, job);
    return ActionOutcome{.subject = job, .detail = "queued generation job " + job};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto publish_task(db::connection& database, const SettingsSnapshot& settings, const ActingAccount& actor,
                  const PublishTaskRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  if (request.task_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "publishing needs the task whose certified record is being published"));
  }
  if (request.job_id < 1) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "publishing needs the generation job the record came from"));
  }
  try {
    const auto published = cms::api::publish_generated_task(
        database, Actor{.kind = actor.kind, .id = actor.id}, request.task_id, request.task_version,
        request.job_id, generated_task_needs_approval(settings));
    if (!published) {
      return std::unexpected(published.error());
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_PUBLISH_TASK, request.task_id);
    return ActionOutcome{.subject = request.task_id,
                         .detail = "published task " + request.task_id + " from generation job " +
                                   std::to_string(request.job_id)};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto approve_task(db::connection& database, const ActingAccount& actor, const ApproveTaskRequest& request)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  if (request.task_id.empty() || request.task_version < 1) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "approving needs the generated task and its version"));
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_approve);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  try {
    auto found = false;
    auto origin = std::string{};
    auto already_approved = false;
    for (const auto& row : database(sqlpp::select(db::tasks.origin, db::tasks.approvedBy)
                                        .from(db::tasks)
                                        .where(db::tasks.id == request.task_id &&
                                               db::tasks.version == request.task_version))) {
      found = true;
      origin = std::string{row.origin};
      already_approved = row.approvedBy.has_value();
    }
    if (!found) {
      return std::unexpected(Error::make(
          ErrorCode::not_found, "no task " + request.task_id + " version " +
                                    std::to_string(request.task_version)));
    }
    if (origin != cms::db::GENERATED_ORIGIN) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "task " + request.task_id + " is not a generated task, so it needs no approval"));
    }
    if (already_approved) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "task " + request.task_id + " version " +
                                           std::to_string(request.task_version) + " is already approved"));
    }
    database.execute_text(
        "UPDATE tasks SET approved_by = $1::uuid, approved_at = now() WHERE id = $2 AND version = $3",
        {std::string{actor.id}, request.task_id, request.task_version});
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_APPROVE_TASK, request.task_id);
    return ActionOutcome{.subject = request.task_id,
                         .detail = "approved generated task " + request.task_id + " version " +
                                   std::to_string(request.task_version) + " for publishing"};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto create_admin(db::connection& database, const SettingsSnapshot& settings,
                  const ActingAccount& actor, const CreateAdminRequest& request)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }

  const auto admin_id = uuid_v4();
  try {
    for (const auto& role_id : request.role_ids) {
      if (const auto refused = detail::refused_unheld_role(database, actor, role_id)) {
        return std::unexpected(*refused);
      }
    }
    database(sqlpp::insert_into(db::adminAccounts).set(
        db::adminAccounts.id = admin_id, db::adminAccounts.handle = request.handle,
        db::adminAccounts.status = std::string{STATUS_ACTIVE}));
    for (const auto& role_id : request.role_ids) {
      grant_admin_role(database, actor, admin_id, role_id);
    }
    if (!request.password.empty()) {
      const auto stored =
          set_password(database, settings, admin_id, request.password, actor, INVOKED_BY);
      if (!stored) {
        return std::unexpected(stored.error());
      }
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CREATE_ADMIN, admin_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = admin_id,
                       .detail = "created the administrator account " + request.handle};
}

auto create_organisation(db::connection& database, const ActingAccount& actor,
                         const CreateOrganisationRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (request.name.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "a school needs a name"));
  }

  const auto organisation_id = uuid_v4();
  try {
    const auto written =
        database.execute_text(std::string{INSERT_ORGANISATION}, {organisation_id, request.name});
    if (written == 0) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "a school named \"" + request.name + "\" already exists"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CREATE_ORGANISATION,
                 organisation_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = organisation_id, .detail = "added the school " + request.name};
}

auto approve_learner(db::connection& database, const ActingAccount& actor,
                     std::string_view learner_id) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_approve);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }

  try {
    const auto approved = approve_account(database, learner_id, actor, INVOKED_BY);
    if (!approved) {
      return std::unexpected(approved.error());
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = std::string{learner_id},
                       .detail = "approved the learner account"};
}

auto grant_role(db::connection& database, const ActingAccount& actor,
                const GrantRoleRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }

  // One statement decides everything the grant depends on: the administrator and the role must exist, and a
  // pair that is already there writes nothing rather than failing the page with a duplicate key.
  constexpr std::string_view GRANT_SQL = R"(
INSERT INTO admin_roles (admin_id, role_id, granted_by)
SELECT $1::uuid, $2::uuid, $3
WHERE EXISTS (SELECT 1 FROM admin_accounts WHERE id = $1::uuid)
  AND EXISTS (SELECT 1 FROM roles WHERE id = $2::uuid)
ON CONFLICT DO NOTHING)";

  try {
    auto parameters = std::vector<db::bound_value>{request.admin_id, request.role_id};
    if (detail::is_admin_actor(actor)) {
      parameters.emplace_back(std::string{actor.id});
    } else {
      parameters.emplace_back(std::nullptr_t{});
    }
    const auto written =
        database.execute_text(std::string{GRANT_SQL}, std::move(parameters));
    if (written == 0) {
      const auto exists = database.execute_text(
          "SELECT 1 FROM admin_accounts WHERE id = $1::uuid", {request.admin_id});
      if (exists == 0) {
        return std::unexpected(
            Error::make(ErrorCode::not_found, "no administrator with id " + request.admin_id));
      }
      const auto role = database.execute_text("SELECT 1 FROM roles WHERE id = $1::uuid",
                                              {request.role_id});
      if (role == 0) {
        return std::unexpected(Error::make(ErrorCode::not_found, "no role with id " + request.role_id));
      }
      return ActionOutcome{.subject = request.admin_id,
                           .detail = "the administrator already holds that role"};
    }
    // A role is authority, so the grant names the administrator who gave it: without this row the trail
    // says an account holds a role and never says who decided that.
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_GRANT_ROLE, request.admin_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = request.admin_id, .detail = "granted the role"};
}

auto issue_verification_for(db::connection& database, const SettingsSnapshot& settings,
                            const ActingAccount& actor, std::string_view learner_id)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  // A hand-handed setup link works with mail off, so no setting may refuse here.
  (void)settings;
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }

  const auto learner = std::string{learner_id};
  try {
    if (!detail::learner_exists(database, learner_id)) {
      return std::unexpected(Error::make(ErrorCode::not_found, "no such learner: " + learner));
    }
    if (!detail::learner_has_email(database, learner_id)) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "that learner has no email address, so a verification token would reach nobody"));
    }
    const auto token = issue_verification(database, learner_id);
    if (!token) {
      return std::unexpected(token.error());
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_ISSUE_VERIFICATION, learner);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = learner, .detail = "issued a verification token"};
}

auto revoke_admin(db::connection& database, const ActingAccount& actor, std::string_view admin_id)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (admin_id == actor.id) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "an administrator cannot revoke itself"));
  }

  const auto revoked_id = std::string{admin_id};
  try {
    const auto changed = database(sqlpp::update(db::adminAccounts)
                                      .set(db::adminAccounts.status = std::string{ADMIN_STATUS_REVOKED},
                                           db::adminAccounts.revokedAt = db::now_stamp())
                                      .where(db::adminAccounts.id == revoked_id));
    if (changed == 0) {
      return std::unexpected(
          Error::make(ErrorCode::not_found, "no such administrator: " + revoked_id));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_REVOKE_ADMIN, revoked_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = revoked_id, .detail = "revoked the administrator account"};
}

auto close_account(db::connection& database, const ActingAccount& actor, std::string_view learner_id)
    -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }

  const auto learner = std::string{learner_id};
  // The tombstone is the account's own id behind a prefix, so it satisfies the handle shape and reads back as
  // no person; a row written before the prefix was reserved can still hold it, so the write names that refusal.
  const auto tombstone = std::string{TOMBSTONE_HANDLE_PREFIX} + learner;
  constexpr std::string_view CLOSE_SQL = R"(
UPDATE learner_accounts
   SET handle = $2, email = NULL, email_verified_at = NULL, password_hash = NULL, level_id = NULL,
       status = 'closed'
 WHERE id = $1::uuid AND status <> 'closed'
)";

  try {
    if (detail::learner_handle_held_by_another(database, tombstone, learner)) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "the tombstone handle for this account is already taken: " + tombstone));
    }
    const auto changed =
        database.execute_text(std::string{CLOSE_SQL}, {learner, tombstone});
    if (changed == 0) {
      if (!detail::learner_exists(database, learner_id)) {
        return std::unexpected(Error::make(ErrorCode::not_found, "no such learner: " + learner));
      }
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the learner account is already closed: " + learner));
    }
    // Closing is the erasure (ADR 0064, ADR 0074): the programs go with the identity, and a comparison row
    // that names one of them cascades from the submission foreign key.
    database.execute_text("DELETE FROM submissions WHERE account_id = $1::uuid", {learner});
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CLOSE_ACCOUNT, learner);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = learner,
                       .detail = "closed the learner account and removed what identifies it"};
}

auto create_classroom(db::connection& database, const ActingAccount& actor,
                      const CreateClassroomRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed = authorize(database, actor.kind, actor.id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (request.name.find_first_not_of(" \t") == std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "a classroom needs a name"));
  }

  const auto classroom_id = uuid_v4();
  try {
    const auto written = database.execute_text(std::string{INSERT_CLASSROOM},
                                               {classroom_id, request.name, std::string{actor.id}});
    if (written == 0) {
      return std::unexpected(Error::make(
          ErrorCode::conflict,
          "this administrator already owns a classroom named \"" + request.name + "\""));
    }
    const auto joined = database.execute_text(
        std::string{INSERT_CLASSROOM_MEMBER},
        {classroom_id, std::string{"admin"}, std::string{actor.id}, std::string{"owner"}});
    if (joined == 0) {
      return std::unexpected(Error::make(ErrorCode::conflict,
                                         "the creator could not be made the classroom's owner"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_CREATE_CLASSROOM, classroom_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = classroom_id, .detail = "created the classroom " + request.name};
}

auto admit_member(db::connection& database, const ActingAccount& actor,
                  const AdmitMemberRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed =
      authorize_in_classroom(database, actor, request.classroom_id, Capability::user_approve);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  if (request.member_kind != "learner" && request.member_kind != "admin") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a classroom member is a learner or an administrator"));
  }
  if (request.role != "learner" && request.role != "teacher") {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "a member is admitted as a learner or a teacher; ownership is handed on"));
  }

  try {
    const auto written = database.execute_text(
        std::string{INSERT_CLASSROOM_MEMBER},
        {request.classroom_id, request.member_kind, request.member_id, request.role});
    if (written == 0) {
      return std::unexpected(Error::make(ErrorCode::conflict,
                                         "that account is already a member of this classroom"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_ADMIT_MEMBER, request.classroom_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = request.classroom_id,
                       .detail = "admitted " + request.member_id + " as a " + request.role};
}
SQLPP_CREATE_NAME_TAG(owner_count);
using owner_count_row =
    ::sqlpp::result_row_t<::sqlpp::field_spec_t<owner_count_t::_sqlpp_name_tag, ::sqlpp::integral>>;

constexpr std::string_view COUNT_OWNERS = R"(
SELECT count(*) AS owner_count FROM classroom_members WHERE classroom_id = $1::uuid AND role = 'owner'
)";

constexpr std::string_view PROMOTE_MEMBER = R"(
UPDATE classroom_members SET role = 'owner'
WHERE classroom_id = $1::uuid AND admin_id = $2::uuid AND role = 'teacher'
)";

constexpr std::string_view DEMOTE_MEMBER = R"(
UPDATE classroom_members SET role = 'teacher'
WHERE classroom_id = $1::uuid AND admin_id = $2::uuid AND role = 'owner'
)";

constexpr std::string_view DELETE_MEMBER = R"(
DELETE FROM classroom_members WHERE classroom_id = $1::uuid AND admin_id = $2::uuid
)";

constexpr std::string_view ACTION_HAND_ON = "classroom.hand_on";
constexpr std::string_view ACTION_LEAVE = "classroom.leave";

auto owners_in(db::connection& database, std::string_view classroom_id) -> Result<std::int64_t> {
  try {
    auto rows = database.query_text(std::string{COUNT_OWNERS}, {std::string{classroom_id}});
    for (const auto& row : ::sqlpp::result_t<db::result, owner_count_row>{std::move(rows)}) {
      return row.owner_count;
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return std::int64_t{0};
}

auto hand_on_classroom(db::connection& database, const ActingAccount& actor,
                       const HandOnClassroomRequest& request) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto allowed =
      authorize_in_classroom(database, actor, request.classroom_id, Capability::user_write);
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  try {
    const auto demoted =
        database.execute_text(std::string{DEMOTE_MEMBER}, {request.classroom_id, actor.id});
    if (demoted == 0) {
      return std::unexpected(Error::make(ErrorCode::permission_denied,
                                         "ownership is handed on by its owner, and this account is not one"));
    }
    const auto promoted =
        database.execute_text(std::string{PROMOTE_MEMBER}, {request.classroom_id, request.new_owner_id});
    if (promoted == 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "the successor must already be a teacher in this classroom"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_HAND_ON, request.classroom_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = request.classroom_id,
                       .detail = "handed ownership to " + request.new_owner_id};
}

auto leave_classroom(db::connection& database, const ActingAccount& actor,
                     std::string_view classroom_id) -> Result<ActionOutcome> {
  if (const auto refused = detail::unknown_actor(actor)) {
    return std::unexpected(*refused);
  }
  const auto role = classroom_role_of(database, actor.kind, actor.id, classroom_id);
  if (!role) {
    return std::unexpected(role.error());
  }
  if (!role->has_value()) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "this account is no member of the classroom " +
                                           std::string{classroom_id}));
  }
  try {
    if (**role == ClassroomRole::owner) {
      const auto owners = owners_in(database, classroom_id);
      if (!owners) {
        return std::unexpected(owners.error());
      }
      if (*owners <= 1) {
        return std::unexpected(Error::make(ErrorCode::conflict,
                                           "the last owner cannot leave: hand ownership on first"));
      }
    }
    const auto removed = database.execute_text(std::string{DELETE_MEMBER},
                                               {std::string{classroom_id}, std::string{actor.id}});
    if (removed == 0) {
      return std::unexpected(Error::make(ErrorCode::not_found, "no membership was removed"));
    }
    record_audit(database, actor.kind, actor.id, INVOKED_BY, ACTION_LEAVE, classroom_id);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return ActionOutcome{.subject = std::string{classroom_id}, .detail = "left the classroom"};
}
}  // namespace cms::api
