#include <cms/generate/claim.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>

namespace cms::generate {
namespace {

// One statement, because a claim assembled from a read and a write is two workers' chance to read the same row.
// `SKIP LOCKED` is the concurrency story: a row another worker is claiming right now is skipped rather than
// waited for, and the lock the subquery takes holds until this update has written the claim.
constexpr std::string_view CLAIM_SQL = R"claim(
UPDATE generation_jobs
SET claimed_by = $1, claimed_at = now(),
    lease_expires_at = now() + make_interval(secs => $2::int),
    state = 'running', attempts = attempts + 1, updated_at = now()
WHERE id = (SELECT id FROM generation_jobs
            WHERE state = 'queued'
               OR (state = 'running' AND lease_expires_at < now())
            ORDER BY created_at, id
            LIMIT 1
            FOR UPDATE SKIP LOCKED)
RETURNING id, task_id, task_version, attempts, claimed_by, lease_expires_at
)claim";

// The joint is the holder: a worker whose lease expired has no claim left to end, and the condition says so
// without a second read.
constexpr std::string_view FINISH_SQL = R"finish(
UPDATE generation_jobs
SET claimed_by = NULL, claimed_at = NULL, lease_expires_at = NULL,
    state = $2::generation_state, updated_at = now()
WHERE id = $1 AND claimed_by = $3
RETURNING id
)finish";

constexpr std::string_view CLAIM_FOR_SQL = R"claim(
UPDATE generation_jobs
SET claimed_by = $1, claimed_at = now(),
    lease_expires_at = now() + make_interval(secs => $2::int),
    state = 'running', attempts = attempts + 1, updated_at = now()
WHERE id = $3 AND (state = 'queued'
                   OR (state = 'running' AND lease_expires_at < now()))
RETURNING id, task_id, task_version, attempts, claimed_by, lease_expires_at
)claim";

constexpr std::string_view CANCEL_SQL = R"cancel(
UPDATE generation_jobs
SET state = 'cancelled', claimed_by = NULL, claimed_at = NULL, lease_expires_at = NULL,
    updated_at = now()
WHERE id = $1 AND state IN ('queued', 'running', 'awaiting-evidence')
RETURNING id
)cancel";

constexpr std::string_view FAIL_SQL = R"fail(
UPDATE generation_jobs
SET state = 'failed', claimed_by = NULL, claimed_at = NULL, lease_expires_at = NULL,
    updated_at = now()
WHERE id = $1 AND state IN ('queued', 'running', 'awaiting-evidence')
RETURNING id
)fail";

constexpr std::string_view RENEW_SQL = R"renew(
UPDATE generation_jobs
SET lease_expires_at = now() + make_interval(secs => $3::int), updated_at = now()
WHERE id = $1 AND claimed_by = $2 AND state = 'running'
RETURNING id
)renew";

constexpr std::string_view RELEASE_SQL = R"release(
UPDATE generation_jobs
SET state = 'queued', claimed_by = NULL, claimed_at = NULL, lease_expires_at = NULL,
    updated_at = now()
WHERE id = $1 AND claimed_by = $2 AND state = 'running'
RETURNING id
)release";

constexpr std::string_view RESUME_SQL = R"resume(
SELECT id, task_id, task_version, attempts, claimed_by, lease_expires_at
FROM generation_jobs
WHERE id = $1 AND claimed_by = $2 AND state = 'running'
)resume";

constexpr std::string_view CLAIM_SKIP_SQL = R"claim(
UPDATE generation_jobs
SET claimed_by = $1, claimed_at = now(),
    lease_expires_at = now() + make_interval(secs => $2::int),
    state = 'running', attempts = attempts + 1, updated_at = now()
WHERE id = (SELECT id FROM generation_jobs
            WHERE (state = 'queued' OR (state = 'running' AND lease_expires_at < now()))
              AND id <> ALL($3::bigint[])
            ORDER BY created_at, id
            LIMIT 1
            FOR UPDATE SKIP LOCKED)
RETURNING id, task_id, task_version, attempts, claimed_by, lease_expires_at
)claim";

constexpr std::string_view ENDINGS = "awaiting-evidence, done or failed";

using claim_id_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::Id>;
using claim_task_id_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::TaskId>;
using claim_task_version_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::TaskVersion>;
using claim_attempts_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::Attempts>;
using claim_worker_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::ClaimedBy>;
using claim_lease_tag = ::sqlpp::name_tag_of_t<cms::db::GenerationJobs_::LeaseExpiresAt>;

using claim_row = ::sqlpp::result_row_t<
    ::sqlpp::field_spec_t<claim_id_tag, ::sqlpp::integral>,
    ::sqlpp::field_spec_t<claim_task_id_tag, ::sqlpp::text>,
    ::sqlpp::field_spec_t<claim_task_version_tag, ::sqlpp::integral>,
    ::sqlpp::field_spec_t<claim_attempts_tag, ::sqlpp::integral>,
    ::sqlpp::field_spec_t<claim_worker_tag, ::sqlpp::text>,
    ::sqlpp::field_spec_t<claim_lease_tag, ::sqlpp::timestamp>>;

using finished_row = ::sqlpp::result_row_t<::sqlpp::field_spec_t<claim_id_tag, ::sqlpp::integral>>;

auto claimed_from(const claim_row& row) -> JobClaim {
  return JobClaim{.id = row.id,
                  .task_id = std::string{row.taskId},
                  .task_version = static_cast<std::int32_t>(row.taskVersion),
                  .attempts = static_cast<std::int32_t>(row.attempts),
                  .worker = std::string{row.claimedBy},
                  .lease_expires_at = row.leaseExpiresAt};
}

auto is_ending(std::string_view outcome) -> bool {
  return outcome == "awaiting-evidence" || outcome == "done" || outcome == "failed";
}

auto integer_from(std::string_view text) -> std::int64_t {
  auto value = std::int64_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  return parsed.ec == std::errc{} ? value : 0;
}

auto claim_from_pg(const cms::db::PgResult& rows, int row, cms::db::timestamp lease) -> JobClaim {
  return JobClaim{.id = integer_from(rows.text(row, 0)),
                  .task_id = std::string{rows.text(row, 1)},
                  .task_version = static_cast<std::int32_t>(integer_from(rows.text(row, 2))),
                  .attempts = static_cast<std::int32_t>(integer_from(rows.text(row, 3))),
                  .worker = std::string{rows.text(row, 4)},
                  .lease_expires_at = lease};
}

}  // namespace

auto claim_job(cms::db::connection& database, std::string_view worker, std::chrono::seconds lease)
    -> Result<std::optional<JobClaim>> {
  if (worker.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker name to write beside the moment"));
  }
  if (lease.count() <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim's lease must be a positive number of seconds"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, claim_row>{database.query_text(
        std::string{CLAIM_SQL}, {std::string{worker}, std::int64_t{lease.count()}})};
    if (rows.empty()) {
      return std::optional<JobClaim>{};
    }
    return std::optional<JobClaim>{claimed_from(rows.front())};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto claim_job_for(cms::db::connection& database, std::string_view worker, std::int64_t job_id,
                   std::chrono::seconds lease) -> Result<std::optional<JobClaim>> {
  if (worker.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker name to write beside the moment"));
  }
  if (lease.count() <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim's lease must be a positive number of seconds"));
  }
  if (job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a claim names a positive generation job id"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, claim_row>{database.query_text(
        std::string{CLAIM_FOR_SQL}, {std::string{worker}, lease.count(), job_id})};
    if (rows.empty()) {
      return std::optional<JobClaim>{};
    }
    return std::optional<JobClaim>{claimed_from(rows.front())};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto finish_claim(cms::db::connection& database, std::int64_t job_id, std::string_view worker,
                  std::string_view outcome) -> Result<void> {
  if (!is_ending(outcome)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a running job ends in " + std::string{ENDINGS} + ", not \"" +
                                           std::string{outcome} + "\""));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, finished_row>{database.query_text(
        std::string{FINISH_SQL}, {job_id, std::string{outcome}, std::string{worker}})};
    if (rows.empty()) {
      return std::unexpected(Error::make(ErrorCode::conflict,
                                         "no claim by \"" + std::string{worker} + "\" holds generation job " +
                                             std::to_string(job_id)));
    }
    database.execute_text("SELECT pg_notify('generator_wake', 'finish')", {});
    return {};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto cancel_job(cms::db::connection& database, std::int64_t job_id) -> Result<bool> {
  if (job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a cancellation names a positive generation job id"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, finished_row>{database.query_text(
        std::string{CANCEL_SQL}, {job_id})};
    return !rows.empty();
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto fail_job(cms::db::connection& database, std::int64_t job_id) -> Result<bool> {
  if (job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a failure names a positive generation job id"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, finished_row>{database.query_text(
        std::string{FAIL_SQL}, {job_id})};
    return !rows.empty();
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto cancel_job(cms::db::PgConnection& database, std::int64_t job_id) -> Result<bool> {
  if (job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a cancellation names a positive generation job id"));
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::int64(job_id)};
  const auto rows = database.exec_params(CANCEL_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return false;
  }
  if (auto woke = notify_generator_wake(database, "cancel"); !woke) {
    return std::unexpected(woke.error());
  }
  return true;
}

auto fail_job(cms::db::PgConnection& database, std::int64_t job_id) -> Result<bool> {
  if (job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a failure names a positive generation job id"));
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::int64(job_id)};
  const auto rows = database.exec_params(FAIL_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  return rows->row_count() > 0;
}

auto renew_claim(cms::db::connection& database, std::int64_t job_id, std::string_view worker,
                 std::chrono::seconds lease) -> Result<bool> {
  if (job_id <= 0 || worker.empty() || lease.count() <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a lease renewal needs a job, a worker and a positive lease"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, finished_row>{database.query_text(
        std::string{RENEW_SQL}, {job_id, std::string{worker}, lease.count()})};
    return !rows.empty();
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto claim_job(cms::db::PgConnection& database, std::string_view worker, std::chrono::seconds lease)
    -> Result<std::optional<JobClaim>> {
  if (worker.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker name to write beside the moment"));
  }
  if (lease.count() <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim's lease must be a positive number of seconds"));
  }
  const cms::db::PgParam params[2] = {cms::db::PgParam::text(worker),
                                      cms::db::PgParam::int64(lease.count())};
  const auto rows = database.exec_params(CLAIM_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return std::optional<JobClaim>{};
  }
  return std::optional<JobClaim>{claim_from_pg(*rows, 0, cms::db::stamp_after(lease.count()))};
}

auto claim_job_for(cms::db::PgConnection& database, std::string_view worker, std::int64_t job_id,
                   std::chrono::seconds lease) -> Result<std::optional<JobClaim>> {
  if (worker.empty() || lease.count() <= 0 || job_id <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a claim names a worker, a positive job id and a positive lease"));
  }
  const cms::db::PgParam params[3] = {cms::db::PgParam::text(worker),
                                      cms::db::PgParam::int64(lease.count()),
                                      cms::db::PgParam::int64(job_id)};
  const auto rows = database.exec_params(CLAIM_FOR_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return std::optional<JobClaim>{};
  }
  return std::optional<JobClaim>{claim_from_pg(*rows, 0, cms::db::stamp_after(lease.count()))};
}

auto resume_claim(cms::db::PgConnection& database, std::string_view worker, std::int64_t job_id)
    -> Result<std::optional<JobClaim>> {
  if (worker.empty() || job_id <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker and a positive job id"));
  }
  const cms::db::PgParam params[2] = {cms::db::PgParam::int64(job_id), cms::db::PgParam::text(worker)};
  const auto rows = database.exec_params(RESUME_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return std::optional<JobClaim>{};
  }
  return std::optional<JobClaim>{claim_from_pg(*rows, 0, cms::db::now_stamp())};
}

auto resume_claim(cms::db::connection& database, std::string_view worker, std::int64_t job_id)
    -> Result<std::optional<JobClaim>> {
  if (worker.empty() || job_id <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker and a positive job id"));
  }
  try {
    auto rows = ::sqlpp::result_t<cms::db::result, claim_row>{database.query_text(
        std::string{RESUME_SQL}, {job_id, std::string{worker}})};
    if (rows.empty()) {
      return std::optional<JobClaim>{};
    }
    return std::optional<JobClaim>{claimed_from(rows.front())};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto release_claim(cms::db::PgConnection& database, std::int64_t job_id, std::string_view worker)
    -> Result<bool> {
  if (job_id <= 0 || worker.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a release names a positive job id and a worker"));
  }
  const cms::db::PgParam params[2] = {cms::db::PgParam::int64(job_id),
                                      cms::db::PgParam::text(worker)};
  const auto rows = database.exec_params(RELEASE_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return false;
  }
  if (auto woke = notify_generator_wake(database, "release"); !woke) {
    return std::unexpected(woke.error());
  }
  return true;
}

auto claim_job_excluding(cms::db::PgConnection& database, std::string_view worker,
                         std::chrono::seconds lease, const std::vector<std::int64_t>& skip_ids)
    -> Result<std::optional<JobClaim>> {
  if (skip_ids.empty()) {
    return claim_job(database, worker, lease);
  }
  if (worker.empty() || lease.count() <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a claim needs a worker and a positive lease"));
  }
  auto array = std::string{"{"};
  for (std::size_t index = 0; index < skip_ids.size(); ++index) {
    if (index > 0) {
      array += ',';
    }
    array += std::to_string(skip_ids[index]);
  }
  array += '}';
  const cms::db::PgParam params[3] = {cms::db::PgParam::text(worker),
                                      cms::db::PgParam::int64(lease.count()),
                                      cms::db::PgParam::text(array)};
  const auto rows = database.exec_params(CLAIM_SKIP_SQL, params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  if (rows->row_count() == 0) {
    return std::optional<JobClaim>{};
  }
  return std::optional<JobClaim>{claim_from_pg(*rows, 0, cms::db::stamp_after(lease.count()))};
}

auto notify_generator_wake(cms::db::PgConnection& database, std::string_view payload) -> Result<void> {
  const cms::db::PgParam params[1] = {cms::db::PgParam::text(payload)};
  const auto rows = database.exec_params("SELECT pg_notify('generator_wake', $1)", params);
  if (!rows) {
    return std::unexpected(Error::make(ErrorCode::unavailable, rows.error().message));
  }
  return {};
}

}  // namespace cms::generate
