#pragma once

#include <cstddef>
#include <cstdint>

#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::submission {

/// @brief Batch settings for draining the submission service's transactional outbox.
struct OutboxRelayConfig {
  std::int32_t batch_size{16};
  std::int64_t published_retention_hours{168};
};

/// @brief Summary of one relay pass.
struct OutboxRelayReport {
  std::size_t claimed{0};
  std::size_t published{0};
  std::size_t failed{0};
};

/// @brief Claims due `outbox_events` rows and publishes them with the mandatory NATS wire headers.
///
/// Rows whose headers are invalid or whose publish fails are rescheduled with exponential backoff
/// via `outbox_events.next_attempt_at`; successful rows are marked published in the same
/// transaction that held the `FOR UPDATE SKIP LOCKED` claim.
/// @param pool Pool holding `cms_submission_app` credentials.
/// @param publisher Abstract NATS publish transport.
/// @param config Batch size and retention settings.
/// @return Relay counts or a database/pool error.
[[nodiscard]] auto relay_outbox_once(db::PgPool& pool, cms::bus::BusPublisher& publisher,
                                     OutboxRelayConfig config = {}) -> Result<OutboxRelayReport>;

}  // namespace cms::submission
