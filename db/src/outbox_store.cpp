#include <cms/db/outbox_store.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <sstream>

namespace cms::db {

namespace {

[[nodiscard]] auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(), [](unsigned char ch) {
    return std::isspace(ch) != 0;
  });
}

[[nodiscard]] auto truncate_utf8_safe(std::string_view text, std::size_t max_bytes) -> std::string {
  if (text.size() <= max_bytes) {
    return std::string(text);
  }
  std::size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
    --end;
  }
  return std::string(text.substr(0, end));
}

[[nodiscard]] auto parse_int32_field(std::string_view text) -> cms::Result<std::int32_t> {
  std::int32_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::internal, "failed to parse integer field in outbox_events: " + std::string(text)));
  }
  return value;
}

[[nodiscard]] auto validate_record(const OutboxRecord& record) -> cms::Result<void> {
  std::vector<std::string> problems;
  if (record.aggregate_type.empty() || is_blank(record.aggregate_type)) {
    problems.emplace_back("aggregate_type must be non-empty");
  }
  if (record.aggregate_id.empty() || is_blank(record.aggregate_id)) {
    problems.emplace_back("aggregate_id must be non-empty");
  }
  if (record.subject.empty() || is_blank(record.subject)) {
    problems.emplace_back("subject must be non-empty");
  }
  if (record.payload_proto_type.empty() || is_blank(record.payload_proto_type)) {
    problems.emplace_back("payload_proto_type must be non-empty");
  }
  if (record.attempts < 0) {
    problems.emplace_back("attempts must be non-negative");
  }
  if (!problems.empty()) {
    std::ostringstream out;
    out << "invalid OutboxRecord: ";
    for (std::size_t i = 0; i < problems.size(); ++i) {
      if (i > 0) {
        out << "; ";
      }
      out << problems[i];
    }
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument, out.str()));
  }
  return {};
}

}  // namespace

auto OutboxStore::enqueue(PgTransaction& tx, const OutboxRecord& record)
    -> cms::Result<std::string> {
  if (auto valid = validate_record(record); !valid.has_value()) {
    return std::unexpected(valid.error());
  }

  constexpr std::string_view sql =
      "INSERT INTO outbox_events ("
      "  id, aggregate_type, aggregate_id, subject, payload_proto_type,"
      "  payload_bytes, request_id, traceparent, attempts, next_attempt_at"
      ") VALUES ("
      "  COALESCE(NULLIF($1, '')::uuid, gen_random_uuid()),"
      "  $2, $3, $4, $5, $6::bytea, $7, $8, $9::int,"
      "  COALESCE(NULLIF($10, '')::timestamptz, now())"
      ") RETURNING id::text";

  const PgParam params[10] = {
      PgParam::text(record.id),
      PgParam::text(record.aggregate_type),
      PgParam::text(record.aggregate_id),
      PgParam::text(record.subject),
      PgParam::text(record.payload_proto_type),
      PgParam::binary(record.payload_bytes),
      PgParam::text(record.request_id),
      PgParam::text(record.traceparent),
      PgParam::int32(record.attempts),
      PgParam::text(record.next_attempt_at),
  };

  auto result = tx.exec_params(sql, params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() != 1) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::internal, "outbox_events INSERT returned no id"));
  }
  return std::string(result->text(0, 0));
}

auto OutboxStore::claim_due(PgTransaction& tx, std::int32_t batch_size)
    -> cms::Result<std::vector<OutboxRecord>> {
  if (batch_size <= 0) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "batch_size must be greater than 0"));
  }

  constexpr std::string_view sql =
      "SELECT id::text, aggregate_type, aggregate_id, subject, payload_proto_type,"
      "       payload_bytes, request_id, traceparent, attempts,"
      "       next_attempt_at::text, last_error, created_at::text, published_at::text"
      "  FROM outbox_events"
      " WHERE published_at IS NULL"
      "   AND next_attempt_at <= now()"
      " ORDER BY next_attempt_at, id"
      " LIMIT $1::int"
      " FOR UPDATE SKIP LOCKED";

  const PgParam params[1] = {PgParam::int32(batch_size)};
  auto result = tx.exec_params(sql, params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }

  const int rows = result->row_count();
  std::vector<OutboxRecord> records;
  records.reserve(static_cast<std::size_t>(rows));
  for (int row = 0; row < rows; ++row) {
    auto bytes = result->bytea(row, 5);
    if (!bytes.has_value()) {
      return std::unexpected(bytes.error());
    }
    auto attempts = parse_int32_field(result->text(row, 8));
    if (!attempts.has_value()) {
      return std::unexpected(attempts.error());
    }
    OutboxRecord record;
    record.id = std::string(result->text(row, 0));
    record.aggregate_type = std::string(result->text(row, 1));
    record.aggregate_id = std::string(result->text(row, 2));
    record.subject = std::string(result->text(row, 3));
    record.payload_proto_type = std::string(result->text(row, 4));
    record.payload_bytes = std::move(*bytes);
    record.request_id = std::string(result->text(row, 6));
    record.traceparent = std::string(result->text(row, 7));
    record.attempts = *attempts;
    record.next_attempt_at = std::string(result->text(row, 9));
    if (!result->is_null(row, 10)) {
      record.last_error = std::string(result->text(row, 10));
    }
    record.created_at = std::string(result->text(row, 11));
    if (!result->is_null(row, 12)) {
      record.published_at = std::string(result->text(row, 12));
    }
    records.push_back(std::move(record));
  }
  return records;
}

auto OutboxStore::claim_due_leased(PgTransaction& tx,
                                   std::int32_t batch_size,
                                   std::int64_t lease_seconds)
    -> cms::Result<std::vector<OutboxRecord>> {
  constexpr std::int64_t MAX_LEASE_SECONDS = 3600;
  if (lease_seconds < 1 || lease_seconds > MAX_LEASE_SECONDS) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument, "lease_seconds must be within [1, 3600]"));
  }
  auto claimed = claim_due(tx, batch_size);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  constexpr std::string_view lease_sql =
      "UPDATE outbox_events"
      "   SET next_attempt_at = now() + make_interval(secs => $2::double precision)"
      " WHERE id = $1::uuid"
      "   AND published_at IS NULL";
  for (const auto& record : *claimed) {
    const PgParam params[2] = {
        PgParam::text(record.id),
        PgParam::int64(lease_seconds),
    };
    auto leased = tx.exec_params(lease_sql, params);
    if (!leased.has_value()) {
      return std::unexpected(leased.error());
    }
  }
  return claimed;
}

auto OutboxStore::mark_published(PgTransaction& tx, std::string_view id) -> cms::Result<void> {
  if (id.empty() || is_blank(id)) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "outbox event id must be non-empty"));
  }

  constexpr std::string_view sql =
      "UPDATE outbox_events"
      "   SET published_at = now()"
      " WHERE id = $1::uuid"
      "   AND published_at IS NULL";

  const PgParam params[1] = {PgParam::text(id)};
  auto result = tx.exec_params(sql, params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->affected_rows() == 0) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::not_found, "unpublished outbox event not found for id: " + std::string(id)));
  }
  return {};
}

auto OutboxStore::record_failure(PgTransaction& tx,
                                 std::string_view id,
                                 std::int64_t backoff_seconds,
                                 std::string_view error_text) -> cms::Result<void> {
  if (id.empty() || is_blank(id)) {
    return std::unexpected(
        cms::Error::make(cms::ErrorCode::invalid_argument, "outbox event id must be non-empty"));
  }
  constexpr std::int64_t MAX_BACKOFF_SECONDS = 86400 * 7;
  if (backoff_seconds < 0 || backoff_seconds > MAX_BACKOFF_SECONDS) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument,
        "backoff_seconds must be within [0, 604800]"));
  }

  const std::string truncated = truncate_utf8_safe(error_text, MAX_ERROR_BYTES);
  constexpr std::string_view sql =
      "UPDATE outbox_events"
      "   SET attempts = attempts + 1,"
      "       next_attempt_at = now() + make_interval(secs => $2::double precision),"
      "       last_error = $3"
      " WHERE id = $1::uuid"
      "   AND published_at IS NULL";

  const PgParam params[3] = {
      PgParam::text(id),
      PgParam::int64(backoff_seconds),
      PgParam::text(truncated),
  };
  auto result = tx.exec_params(sql, params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->affected_rows() == 0) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::not_found, "unpublished outbox event not found for id: " + std::string(id)));
  }
  return {};
}

auto OutboxStore::prune_expired(PgTransaction& tx, std::int64_t published_retention_hours)
    -> cms::Result<OutboxPruneResult> {
  if (published_retention_hours < 0 ||
      published_retention_hours > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument,
        "published_retention_hours must be within [0, INT32_MAX]"));
  }

  auto keys_result = tx.exec_params("DELETE FROM idempotency_keys WHERE expires_at < now()", {});
  if (!keys_result.has_value()) {
    return std::unexpected(keys_result.error());
  }

  const PgParam params[1] = {PgParam::int32(static_cast<std::int32_t>(published_retention_hours))};
  auto outbox_result = tx.exec_params(
      "DELETE FROM outbox_events"
      " WHERE published_at IS NOT NULL"
      "   AND published_at < now() - make_interval(hours => $1::int)",
      params);
  if (!outbox_result.has_value()) {
    return std::unexpected(outbox_result.error());
  }

  return OutboxPruneResult{
      .idempotency_keys_deleted = keys_result->affected_rows(),
      .outbox_events_deleted = outbox_result->affected_rows(),
  };
}

}  // namespace cms::db
