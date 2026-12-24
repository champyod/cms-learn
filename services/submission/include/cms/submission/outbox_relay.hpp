#pragma once

#include <cstddef>
#include <cstdint>

#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::submission {

/// @brief Batch and claim-lease settings for draining the submission service's transactional outbox.
struct OutboxRelayConfig {
  std::int32_t batch_size{16};
  std::int64_t published_retention_hours{168};
  /// @brief How long a claimed row stays invisible to other relay replicas before retry.
  std::int64_t claim_lease_seconds{60};
};

/// @brief Summary of one relay pass.
struct OutboxRelayReport {
  std::size_t claimed{0};
  std::size_t published{0};
  std::size_t failed{0};
};

/// @brief Claims due `outbox_events` rows and publishes them with the mandatory NATS wire headers.
///
/// The claim transaction only selects and leases rows (pushing `next_attempt_at` forward by the
/// claim lease) and commits before any broker I/O, so no database transaction stays open across
/// NATS publishing. Each row is then marked published or rescheduled with exponential backoff in
/// its own short transaction.
/// @param pool Pool holding `cms_submission_app` credentials.
/// @param publisher Abstract NATS publish transport.
/// @param config Batch size, lease, and retention settings.
/// @return Relay counts or a database/pool error.
[[nodiscard]] auto relay_outbox_once(db::PgPool& pool, cms::bus::BusPublisher& publisher,
                                     OutboxRelayConfig config = {}) -> Result<OutboxRelayReport>;

}  // namespace cms::submission
