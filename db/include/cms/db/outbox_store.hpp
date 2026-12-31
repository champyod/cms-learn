#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::db {

/// @brief One row of the shared `outbox_events` table present in every service database.
struct OutboxRecord {
  std::string id;
  std::string aggregate_type;
  std::string aggregate_id;
  std::string subject;
  std::string payload_proto_type;
  std::vector<std::byte> payload_bytes;
  std::string request_id;
  std::string traceparent;
  std::int32_t attempts{0};
  std::string next_attempt_at;
  std::optional<std::string> last_error;
  std::string created_at;
  std::optional<std::string> published_at;
};

/// @brief Row counts returned by `OutboxStore::prune_expired`.
struct OutboxPruneResult {
  std::int64_t idempotency_keys_deleted{0};
  std::int64_t outbox_events_deleted{0};
};

/// @brief Stateless transactional operations over `outbox_events` and `idempotency_keys`.
struct OutboxStore {
  static constexpr std::size_t MAX_ERROR_BYTES = 2048;

  /// @brief Inserts a new outbox event inside @p tx using binary-safe `bytea` binding.
  /// @param tx Active database transaction.
  /// @param record Event payload and routing metadata; if `id` is empty PostgreSQL generates one.
  /// @return The stored UUID text on success, otherwise an error.
  [[nodiscard]] static auto enqueue(PgTransaction& tx, const OutboxRecord& record)
      -> cms::Result<std::string>;

  /// @brief Claims up to @p batch_size due unpublished rows with `FOR UPDATE SKIP LOCKED`.
  /// @param tx Active database transaction that retains the row locks until commit/rollback.
  /// @param batch_size Maximum number of rows to claim (must be positive).
  /// @return Claimed outbox rows ordered by `(next_attempt_at, id)`.
  [[nodiscard]] static auto claim_due(PgTransaction& tx, std::int32_t batch_size)
      -> cms::Result<std::vector<OutboxRecord>>;

  /// @brief Claims due unpublished rows with `FOR UPDATE SKIP LOCKED` and leases `next_attempt_at`.
  /// @param tx Active database transaction.
  /// @param batch_size Maximum number of rows to claim (must be positive).
  /// @param lease_seconds Lease duration in seconds within [1, 3600].
  /// @return Claimed and leased outbox rows ordered by `(next_attempt_at, id)`.
  [[nodiscard]] static auto claim_due_leased(PgTransaction& tx,
                                             std::int32_t batch_size,
                                             std::int64_t lease_seconds)
      -> cms::Result<std::vector<OutboxRecord>>;

  /// @brief Marks an unpublished outbox event as published at `now()`.
  /// @param tx Active database transaction.
  /// @param id UUID text of the event.
  /// @return Success when one row is updated, `ErrorCode::not_found` if absent or already published.
  [[nodiscard]] static auto mark_published(PgTransaction& tx, std::string_view id)
      -> cms::Result<void>;

  /// @brief Records a failed publish attempt, bumps `next_attempt_at`, and truncates `last_error`.
  /// @param tx Active database transaction.
  /// @param id UUID text of the event.
  /// @param backoff_seconds Non-negative delay before the next publish attempt.
  /// @param error_text Diagnostic error text truncated safely to `MAX_ERROR_BYTES`.
  /// @return Success when one row is updated, `ErrorCode::not_found` if absent or already published.
  [[nodiscard]] static auto record_failure(PgTransaction& tx,
                                           std::string_view id,
                                           std::int64_t backoff_seconds,
                                           std::string_view error_text) -> cms::Result<void>;

  /// @brief Deletes expired `idempotency_keys` and aged published `outbox_events`.
  /// @param tx Active database transaction (requires DELETE privilege on both tables).
  /// @param published_retention_hours Non-negative retention window in hours for published events.
  /// @return Deleted row counts for both tables.
  [[nodiscard]] static auto prune_expired(PgTransaction& tx,
                                          std::int64_t published_retention_hours)
      -> cms::Result<OutboxPruneResult>;
};

}  // namespace cms::db
