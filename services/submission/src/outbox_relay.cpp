#include <cms/submission/outbox_relay.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/db/outbox_store.hpp>

namespace cms::submission {
namespace {

constexpr std::int32_t MAX_BATCH_SIZE = 1000;
constexpr std::int64_t MIN_LEASE_SECONDS = 1;
constexpr std::int64_t MAX_LEASE_SECONDS = 3600;
constexpr std::int64_t MAX_BACKOFF_SECONDS = 3600;

auto failure_backoff_seconds(std::int32_t attempts) -> std::int64_t {
  const auto policy = cms::bus::RelayPolicy{};
  const auto milliseconds = cms::bus::compute_backoff_ms(std::max<std::int32_t>(attempts, 1), policy);
  const auto seconds = (milliseconds + 999) / 1000;
  return std::clamp<std::int64_t>(seconds, 1, MAX_BACKOFF_SECONDS);
}

/// @return The publish failure reason, or nothing when the broker accepted the record.
auto publish_record(cms::bus::BusPublisher& publisher, const db::OutboxRecord& record)
    -> std::optional<std::string> {
  auto request_id = record.request_id;
  if (request_id.empty()) {
    request_id = "cms-submission-relay";
  }
  auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = record.id,
      .traceparent = record.traceparent,
      .request_id = request_id,
      .proto_type = record.payload_proto_type,
  });
  if (!headers.has_value()) {
    return headers.error().message;
  }
  const auto payload = std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()),
      record.payload_bytes.size()};
  auto published =
      publisher.publish(record.subject, std::span<const std::pair<std::string, std::string>>{*headers},
                        payload);
  if (!published.has_value()) {
    return published.error().message;
  }
  return std::nullopt;
}

auto claim_leased(db::PgPool& pool, std::int32_t batch_size, std::int64_t lease_seconds)
    -> Result<std::vector<db::OutboxRecord>> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto claimed = db::OutboxStore::claim_due(*tx, batch_size);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  for (const auto& record : *claimed) {
    const std::array<db::PgParam, 2> params{db::PgParam::text(record.id),
                                            db::PgParam::int64(lease_seconds)};
    auto leased = tx->exec_params(
        "UPDATE outbox_events"
        "   SET next_attempt_at = now() + make_interval(secs => $2::double precision)"
        " WHERE id = $1::uuid AND published_at IS NULL",
        params);
    if (!leased.has_value()) {
      return std::unexpected(leased.error());
    }
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return claimed;
}

auto mark_published(db::PgPool& pool, std::string_view id) -> Result<void> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto marked = db::OutboxStore::mark_published(*tx, id);
  if (!marked.has_value()) {
    return std::unexpected(marked.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

auto record_failure(db::PgPool& pool, std::string_view id, std::int64_t backoff_seconds,
                    std::string_view reason) -> Result<void> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto recorded = db::OutboxStore::record_failure(*tx, id, backoff_seconds, reason);
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

}  // namespace

auto relay_outbox_once(db::PgPool& pool, cms::bus::BusPublisher& publisher,
                       OutboxRelayConfig config) -> Result<OutboxRelayReport> {
  if (config.batch_size <= 0 || config.batch_size > MAX_BATCH_SIZE) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox relay batch_size must be in 1..1000"));
  }
  if (config.claim_lease_seconds < MIN_LEASE_SECONDS ||
      config.claim_lease_seconds > MAX_LEASE_SECONDS) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "outbox relay claim_lease_seconds must be in 1..3600"));
  }
  auto claimed = claim_leased(pool, config.batch_size, config.claim_lease_seconds);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  auto report = OutboxRelayReport{.claimed = claimed->size(), .published = 0, .failed = 0};
  for (const auto& record : *claimed) {
    const auto failure = publish_record(publisher, record);
    if (!failure.has_value()) {
      if (auto marked = mark_published(pool, record.id); !marked.has_value()) {
        return std::unexpected(marked.error());
      }
      ++report.published;
      continue;
    }
    const auto backoff = failure_backoff_seconds(record.attempts + 1);
    if (auto recorded = record_failure(pool, record.id, backoff, *failure); !recorded.has_value()) {
      return std::unexpected(recorded.error());
    }
    ++report.failed;
  }
  return report;
}

}  // namespace cms::submission
