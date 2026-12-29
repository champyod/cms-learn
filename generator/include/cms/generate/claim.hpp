#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/db/connection.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::generate {

/// How long one claim lasts. A worker that dies holds its job only until this deadline, so the number is the
/// bound on how long a queue can look busy while nothing is working it.
constexpr auto CLAIM_LEASE = std::chrono::seconds{600};

/// @brief One generation job a worker has taken, and the deadline it holds it until.
struct JobClaim {
  std::int64_t id{0};
  std::string task_id;
  std::int32_t task_version{0};
  /// The attempt this claim is, counted from one: the first worker to take a job makes it 1, a worker that took
  /// it over from an expired lease makes it 2, and a record that says "attempt 3" is a job three workers tried.
  std::int32_t attempts{0};
  std::string worker;
  cms::db::timestamp lease_expires_at{};
};

/// @brief Takes the oldest queued job, or a running one whose lease expired, in one statement.
///
/// The statement is one UPDATE whose subquery locks exactly one row with `FOR UPDATE SKIP LOCKED`: a row another
/// worker is claiming at this instant is not a row this one waits for and not a row it can be handed twice,
/// because the lock holds until the update that named it has written the claim (ADR 0015).
///
/// @param database The worker's connection.
/// @param worker The name a person reads after a worker dies without clearing its claim.
/// @param lease How long the claim lasts before another worker may take the job.
/// @return The claim, or nothing when the queue holds nothing claimable.
[[nodiscard]] auto claim_job(cms::db::connection& database, std::string_view worker,
                             std::chrono::seconds lease = CLAIM_LEASE)
    -> Result<std::optional<JobClaim>>;

/// @brief Claims one queued or lease-expired job by its id, for a daemon that dispatches that job.
///
/// @param database The worker's connection.
/// @param worker The name written beside the claim.
/// @param job_id The job the command names.
/// @param lease How long the claim lasts before another worker may take the job.
/// @return The claim, or nothing when the job is not claimable.
[[nodiscard]] auto claim_job_for(cms::db::connection& database, std::string_view worker,
                                 std::int64_t job_id, std::chrono::seconds lease = CLAIM_LEASE)
    -> Result<std::optional<JobClaim>>;

/// @brief Leased libpq variants used by the Postgres job queue and the daemon's worker process.
[[nodiscard]] auto claim_job(cms::db::PgConnection& database, std::string_view worker,
                             std::chrono::seconds lease = CLAIM_LEASE)
    -> Result<std::optional<JobClaim>>;
[[nodiscard]] auto claim_job_for(cms::db::PgConnection& database, std::string_view worker,
                                 std::int64_t job_id, std::chrono::seconds lease = CLAIM_LEASE)
    -> Result<std::optional<JobClaim>>;
[[nodiscard]] auto claim_job_excluding(cms::db::PgConnection& database, std::string_view worker,
                                       std::chrono::seconds lease,
                                       const std::vector<std::int64_t>& skip_ids)
    -> Result<std::optional<JobClaim>>;

/// @brief Reads a running claim already held by @p worker for @p job_id without counting another attempt.
[[nodiscard]] auto resume_claim(cms::db::PgConnection& database, std::string_view worker,
                                std::int64_t job_id) -> Result<std::optional<JobClaim>>;
[[nodiscard]] auto resume_claim(cms::db::connection& database, std::string_view worker,
                                std::int64_t job_id) -> Result<std::optional<JobClaim>>;

/// @brief Releases a running claim back to `queued` for a clean SIGTERM resume (ADR 0091).
[[nodiscard]] auto release_claim(cms::db::PgConnection& database, std::int64_t job_id,
                                 std::string_view worker) -> Result<bool>;

/// @brief Emits NOTIFY generator_wake so idle workers claim the new or cancelled row.
[[nodiscard]] auto notify_generator_wake(cms::db::PgConnection& database,
                                         std::string_view payload = "wake") -> Result<void>;

/// @brief Ends an attempt by its holder: the claim is cleared and the job moves to @p outcome.
///
/// @param job_id The row the claim was taken on.
/// @param worker The holder, so a worker that lost its lease cannot end another's attempt.
/// @param outcome Where the job goes: `awaiting-evidence`, `done` or `failed`, the only endings the record
/// allows from a running job.
/// @return Nothing, or a refusal naming the job when no claim held by @p worker exists.
[[nodiscard]] auto finish_claim(cms::db::connection& database, std::int64_t job_id,
                                std::string_view worker, std::string_view outcome) -> Result<void>;

/// @brief Moves a queued or running job to `cancelled` and releases any claim.
/// @return True when the job moved to cancelled, false when it was already finished or missing.
[[nodiscard]] auto cancel_job(cms::db::connection& database, std::int64_t job_id) -> Result<bool>;

/// @brief Moves a queued or running job to `cancelled` over a leased libpq connection.
/// @return True when the job moved to cancelled, false when it was already finished or missing.
[[nodiscard]] auto cancel_job(cms::db::PgConnection& database, std::int64_t job_id) -> Result<bool>;

/// @brief Moves a queued or running job to `failed` and releases any claim.
/// @return True when the job moved to failed, false when it was already finished or missing.
[[nodiscard]] auto fail_job(cms::db::connection& database, std::int64_t job_id) -> Result<bool>;

/// @brief Moves a queued or running job to `failed` over a leased libpq connection.
/// @return True when the job moved to failed, false when it was already finished or missing.
[[nodiscard]] auto fail_job(cms::db::PgConnection& database, std::int64_t job_id) -> Result<bool>;

/// @brief Extends the lease of a running claim held by @p worker.
/// @return True when the claim was still held and its lease moved; false when the claim was lost.
[[nodiscard]] auto renew_claim(cms::db::connection& database, std::int64_t job_id,
                               std::string_view worker, std::chrono::seconds lease = CLAIM_LEASE)
    -> Result<bool>;

}  // namespace cms::generate
