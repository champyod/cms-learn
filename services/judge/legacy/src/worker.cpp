#include <cms/judge/worker.hpp>

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/settings_loader.hpp>
#include <cms/db/tables.hpp>
#include <cms/settings_read.hpp>

namespace cms::judge {
namespace {

// The lease is an interval rather than a column, so it travels as the statement's second parameter and one
// constant, CLAIM_LEASE, decides how long an abandoned claim lasts.
//
// `SKIP LOCKED` is the whole concurrency story: a row another worker is claiming at this instant is not a
// row this one waits for, and the subquery's row lock holds until the update that names it has set the
// claim, so the row cannot be handed out twice.
/// The setting that decides the site's dialect, and the task field that may override it per task.
constexpr std::string_view CPP_STANDARD_SETTING = "judge.cpp_standard";
constexpr std::string_view CPP_STANDARD_FIELD = "cpp_standard";

/// The setting that decides how much a verdict shows, and the task field that may override it per task.
constexpr std::string_view VERDICT_DETAIL_SETTING = "judge.verdict_detail";
constexpr std::string_view VERDICT_DETAIL_FIELD = "verdict_detail";

/// A jsonb column arrives as text, so a string value carries its quotes: a field's value is the text inside
/// them. Anything that is not a quoted string is handed back as it is and refused by the resolver by name.
auto unquoted(std::string_view jsonb) -> std::string {
  if (jsonb.size() >= 2 && jsonb.front() == '"' && jsonb.back() == '"') {
    return std::string{jsonb.substr(1, jsonb.size() - 2)};
  }
  return std::string{jsonb};
}

constexpr std::string_view CLAIM_SQL = R"claim(
UPDATE submissions SET claimed_by = $1, claimed_at = now()
WHERE id = (SELECT id FROM submissions
            WHERE verdict IS NULL
              AND (claimed_at IS NULL OR claimed_at < now() - make_interval(mins => $2::int))
            ORDER BY id
            LIMIT 1
            FOR UPDATE SKIP LOCKED)
RETURNING id, account_id, task_id, task_version, source
)claim";

constexpr std::string_view RELEASE_SQL = R"release(
UPDATE submissions SET claimed_by = NULL, claimed_at = NULL
WHERE verdict IS NULL
  AND claimed_at < now() - make_interval(mins => $1::int)
)release";

constexpr std::string_view FINISH_SQL = R"finish(
UPDATE submissions
SET verdict = $1::verdict_status, verdict_detail = $2, judged_at = now(),
    claimed_by = NULL, claimed_at = NULL
WHERE id = $3 AND verdict IS NULL
)finish";

/// The judge is the end that learns an acceptance, so it is the end that records the solve (ADR 0022). The
/// row is created when the submission was the learner's first touch of the task (the submit side normally
/// made it already), and `solved_at` only ever moves from null to a value: a rejected submission after an
/// accepted one rewrites nothing, because the coalesce keeps what is there.
constexpr std::string_view RECORD_SOLVE_SQL = R"(
INSERT INTO progress (account_id, task_id, task_version, status, solved_at)
SELECT account_id, task_id, task_version, 'solved', now() FROM submissions WHERE id = $1
ON CONFLICT (account_id, task_id, task_version)
DO UPDATE SET status = 'solved', solved_at = coalesce(progress.solved_at, now())
)";

// The RETURNING list read as a row, in the order the statement returns it. A result row names its members
// through a name tag, and the column's tag type is the one the generated header already declares. The uuid
// columns travel as text, so they decode as a string_view into the driver's row and are copied out before
// that row goes away.
using claim_id_tag = ::sqlpp::name_tag_of_t<cms::db::Submissions_::Id>;
using claim_account_id_tag = ::sqlpp::name_tag_of_t<cms::db::Submissions_::AccountId>;
using claim_task_id_tag = ::sqlpp::name_tag_of_t<cms::db::Submissions_::TaskId>;
using claim_task_version_tag = ::sqlpp::name_tag_of_t<cms::db::Submissions_::TaskVersion>;
using claim_source_tag = ::sqlpp::name_tag_of_t<cms::db::Submissions_::Source>;

using claim_row =
    ::sqlpp::result_row_t<::sqlpp::field_spec_t<claim_id_tag, ::sqlpp::text>,
                         ::sqlpp::field_spec_t<claim_account_id_tag, ::sqlpp::text>,
                         ::sqlpp::field_spec_t<claim_task_id_tag, ::sqlpp::text>,
                         ::sqlpp::field_spec_t<claim_task_version_tag, ::sqlpp::integral>,
                         ::sqlpp::field_spec_t<claim_source_tag, ::sqlpp::text>>;

auto claimed_from(const claim_row& row) -> ClaimedSubmission {
  return ClaimedSubmission{.id = std::string{row.id},
                           .account_id = std::string{row.accountId},
                           .task_id = std::string{row.taskId},
                           .task_version = row.taskVersion,
                           .source = std::string{row.source}};
}

}  // namespace

auto claim_submission(cms::db::connection& database, std::string_view worker_id)
    -> Result<std::optional<ClaimedSubmission>> {
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, claim_row>{
        database.query_text(std::string{CLAIM_SQL},
                            {std::string{worker_id}, std::int64_t{CLAIM_LEASE.count()}})};
    if (rows.empty()) {
      return std::optional<ClaimedSubmission>{};
    }
    return std::optional<ClaimedSubmission>{claimed_from(rows.front())};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

namespace {

/// The value of a setting as text, or the declared default when no row exists.
///
/// The rule lives once (`cms/settings_read.hpp`) and the rows are read once, by the loader the api also uses: a judge
/// that answered a default differently from the api would hand a learner a limit the site never promised.
auto setting_value(db::connection& database, std::string_view key) -> Result<std::string> {
  try {
    const auto snapshot = cms::db::load_settings(database);
    if (!snapshot) {
      return std::unexpected(snapshot.error());
    }
    const auto& loaded = *snapshot;
    return cms::setting_value_text(*loaded, key);
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

/// The text one task field holds, when the task declares it. A jsonb column arrives as text, so a string
/// value carries its quotes; unquoted() hands the text inside them back.
auto task_field_value(db::connection& database, std::string_view task_id, std::int64_t task_version,
                      std::string_view field_key) -> Result<std::optional<std::string>> {
  try {
    for (const auto& row :
         database(sqlpp::select(db::taskFieldValues.value)
                      .from(db::taskFieldValues)
                      .where(db::taskFieldValues.taskId == std::string{task_id} &&
                             db::taskFieldValues.taskVersion == task_version &&
                             db::taskFieldValues.fieldKey == std::string{field_key}))) {
      return std::optional<std::string>{unquoted(std::string_view{row.value})};
    }
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
  return std::optional<std::string>{};
}

}  // namespace

auto site_cpp_standard(db::connection& database) -> Result<std::string> {
  return setting_value(database, CPP_STANDARD_SETTING);
}

auto task_cpp_standard(db::connection& database, std::string_view task_id, std::int64_t task_version)
    -> Result<std::optional<std::string>> {
  return task_field_value(database, task_id, task_version, CPP_STANDARD_FIELD);
}

auto site_verdict_detail(db::connection& database) -> Result<std::string> {
  return setting_value(database, VERDICT_DETAIL_SETTING);
}

auto task_verdict_detail(db::connection& database, std::string_view task_id, std::int64_t task_version)
    -> Result<std::optional<std::string>> {
  return task_field_value(database, task_id, task_version, VERDICT_DETAIL_FIELD);
}

auto release_stale_claims(cms::db::connection& database, std::chrono::minutes age)
    -> Result<std::size_t> {
  try {
    return database.execute_text(std::string{RELEASE_SQL}, {std::int64_t{age.count()}});
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto finish_submission(cms::db::connection& database, std::string_view submission_id,
                       const Judgement& judgement) -> Result<void> {
  try {
    const auto written = database.execute_text(
        std::string{FINISH_SQL},
        {std::string{database_verdict(judgement.verdict)}, judgement.detail,
         std::string{submission_id}});
    if (written != 1) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "submission " + std::string{submission_id} +
                                   " is no longer an unjudged claimed row"));
    }
    if (judgement.verdict == SubmissionVerdict::accepted) {
      database.execute_text(std::string{RECORD_SOLVE_SQL}, {std::string{submission_id}});
    }
    return {};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

}  // namespace cms::judge
