#include <cms/submission/outbox_relay.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/db/outbox_store.hpp>
#include <cms/obs/observability.hpp>

namespace cms::submission {
namespace {

constexpr std::int32_t MAX_BATCH_SIZE = 1000;
constexpr std::int64_t MIN_LEASE_SECONDS = 1;
constexpr std::int64_t MAX_LEASE_SECONDS = 3600;
constexpr std::int64_t MAX_BACKOFF_SECONDS = 3600;
constexpr cms::bus::RelayPolicy RELAY_POLICY{};
constexpr std::string_view DOMAIN_EVENT_SUBJECT_PREFIX = "cms.domain.";
constexpr std::string_view JUDGE_EVENT_SUBJECT_PREFIX = "cms.judge.events.";
constexpr std::string_view JUDGE_JOB_SUBJECT_PREFIX = "cms.judge.jobs.";
constexpr std::string_view CONTROL_SUBJECT_PREFIX = "cms.control.";

auto with_traceparent(std::string_view raw) -> std::string {
  if (cms::obs::parse_traceparent(raw).has_value()) {
    return std::string{raw};
  }
  auto generated = cms::obs::generate_trace_context(true);
  return generated.has_value() ? generated->format_traceparent() : std::string{raw};
}

auto stream_for_subject(std::string_view subject) -> std::string {
  if (subject.starts_with(DOMAIN_EVENT_SUBJECT_PREFIX)) {
    return "CMS_DOMAIN_EVENTS";
  }
  if (subject.starts_with(JUDGE_JOB_SUBJECT_PREFIX)) {
    return "CMS_JUDGE_JOBS";
  }
  if (subject.starts_with(JUDGE_EVENT_SUBJECT_PREFIX)) {
    return "CMS_JUDGE_EVENTS";
  }
  if (subject.starts_with(CONTROL_SUBJECT_PREFIX)) {
    return "CMS_CONTROL_EVENTS";
  }
  return "CMS_DOMAIN_EVENTS";
}

auto to_entries(const std::vector<db::OutboxRecord>& records) -> std::vector<cms::bus::OutboxEntry> {
  auto entries = std::vector<cms::bus::OutboxEntry>{};
  entries.reserve(records.size());
  for (const auto& record : records) {
    entries.push_back(cms::bus::OutboxEntry{
        .id = record.id,
        .stream_name = stream_for_subject(record.subject),
        .subject = record.subject,
        .proto_type = record.payload_proto_type,
        .payload = std::vector<std::uint8_t>{
            reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()),
            reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()) +
                record.payload_bytes.size()},
        .request_id = record.request_id.empty() ? std::string{"cms-submission-relay"}
                                                : record.request_id,
        .traceparent = with_traceparent(record.traceparent),
        .attempts = record.attempts,
        .next_attempt_epoch_ms = 0,
        .last_error = record.last_error.value_or(std::string{}),
        .published = record.published_at.has_value(),
        .dead_lettered = false,
    });
  }
  return entries;
}

auto claim_due(db::PgPool& pool, std::int32_t batch_size, std::int64_t lease_seconds)
    -> Result<std::vector<cms::bus::OutboxEntry>> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto claimed = db::OutboxStore::claim_due_leased(*tx, batch_size, lease_seconds);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return to_entries(*claimed);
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

auto record_failure(db::PgPool& pool, std::string_view id, std::int64_t backoff_ms,
                    std::string_view reason) -> Result<void> {
  const auto seconds = std::clamp<std::int64_t>((backoff_ms + 999) / 1000, 1, MAX_BACKOFF_SECONDS);
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto recorded = db::OutboxStore::record_failure(*tx, id, seconds, reason);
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
  auto relay = cms::bus::OutboxRelay{publisher, RELAY_POLICY};
  const auto adapter = cms::bus::OutboxStoreAdapter{
      .claim_due = [&pool, lease = config.claim_lease_seconds](std::int32_t batch) {
        return claim_due(pool, batch, lease);
      },
      .mark_published = [&pool](std::string_view id) { return mark_published(pool, id); },
      .record_failure = [&pool](std::string_view id, std::int64_t backoff_ms,
                                std::string_view reason) {
        return record_failure(pool, id, backoff_ms, reason);
      },
  };
  auto report = relay.relay_batch(adapter, config.batch_size);
  if (!report.has_value()) {
    return std::unexpected(report.error());
  }
  return OutboxRelayReport{
      .claimed = report->claimed,
      .published = report->published,
      .failed = report->failed,
  };
}

}  // namespace cms::submission
