#include <cms/submission/outbox_relay.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <cms/db/outbox_store.hpp>

namespace cms::submission {
namespace {

constexpr std::int32_t MAX_BATCH_SIZE = 1000;
constexpr std::int64_t MAX_BACKOFF_SECONDS = 3600;

auto failure_backoff_seconds(std::int32_t attempts) -> std::int64_t {
  const auto policy = cms::bus::RelayPolicy{};
  const auto milliseconds = cms::bus::compute_backoff_ms(std::max<std::int32_t>(attempts, 1), policy);
  const auto seconds = (milliseconds + 999) / 1000;
  return std::clamp<std::int64_t>(seconds, 1, MAX_BACKOFF_SECONDS);
}

auto fail_record(db::PgTransaction& tx, const db::OutboxRecord& record, std::string_view reason)
    -> Result<void> {
  const auto backoff = failure_backoff_seconds(record.attempts + 1);
  return db::OutboxStore::record_failure(tx, record.id, backoff, reason);
}

auto publish_record(db::PgTransaction& tx, cms::bus::BusPublisher& publisher,
                    const db::OutboxRecord& record) -> Result<bool> {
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
    auto recorded = fail_record(tx, record, headers.error().message);
    if (!recorded.has_value()) {
      return std::unexpected(recorded.error());
    }
    return false;
  }
  const auto payload = std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()),
      record.payload_bytes.size()};
  auto published =
      publisher.publish(record.subject, std::span<const std::pair<std::string, std::string>>{*headers},
                        payload);
  if (!published.has_value()) {
    auto recorded = fail_record(tx, record, published.error().message);
    if (!recorded.has_value()) {
      return std::unexpected(recorded.error());
    }
    return false;
  }
  auto marked = db::OutboxStore::mark_published(tx, record.id);
  if (!marked.has_value()) {
    return std::unexpected(marked.error());
  }
  return true;
}

}  // namespace

auto relay_outbox_once(db::PgPool& pool, cms::bus::BusPublisher& publisher,
                       OutboxRelayConfig config) -> Result<OutboxRelayReport> {
  if (config.batch_size <= 0 || config.batch_size > MAX_BATCH_SIZE) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox relay batch_size must be in 1..1000"));
  }
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto claimed = db::OutboxStore::claim_due(*tx, config.batch_size);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  auto report = OutboxRelayReport{.claimed = claimed->size(), .published = 0, .failed = 0};
  for (const auto& record : *claimed) {
    auto outcome = publish_record(*tx, publisher, record);
    if (!outcome.has_value()) {
      return std::unexpected(outcome.error());
    }
    if (*outcome) {
      ++report.published;
    } else {
      ++report.failed;
    }
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return report;
}

}  // namespace cms::submission
