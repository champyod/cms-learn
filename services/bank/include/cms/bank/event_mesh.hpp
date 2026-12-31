#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::bank {

class BankCache;

inline constexpr std::string_view BANK_DOMAIN_DURABLE = "domain-event-bank";
inline constexpr std::string_view BANK_CONFIG_WATCHER_PREFIX = "service-config-watcher-bank-";
inline constexpr std::string_view BANK_DOMAIN_DLQ_SUBJECT = "cms.dlq.domain.events";
inline constexpr std::string_view BANK_CONTROL_DLQ_SUBJECT = "cms.dlq.control.events";

/// @brief Loads the shared NATS client config from CMS_NATS_URL and TLS environment variables.
[[nodiscard]] auto load_bank_nats_config_from_env() -> Result<cms::bus::NatsClientConfig>;

/// @brief Instance suffix for the per-instance config watcher durable name.
[[nodiscard]] auto bank_instance_name() -> std::string;

/// @brief Options for the durable `domain-event-bank` consumer on CMS_DOMAIN_EVENTS.
[[nodiscard]] auto bank_domain_consumer_options() -> cms::bus::PullConsumerOptions;

/// @brief Options for the `service-config-watcher-bank-<instance>` consumer on CMS_CONTROL_EVENTS.
[[nodiscard]] auto bank_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions;

/// @brief Publishes due bank outbox rows through core::OutboxRelay with PubAck confirmation.
[[nodiscard]] auto bank_relay_outbox_once(cms::db::PgPool& pool, cms::bus::BusPublisher& publisher,
                                          std::int32_t batch_size = 64)
    -> Result<cms::bus::OutboxBatchReport>;

/// @brief Live configuration metadata updated from cms.control.snapshot.updated events.
struct BankLiveConfig {
  mutable std::mutex mutex;
  std::int64_t active_version{0};
  std::string snapshot_digest;
  std::vector<std::string> changed_keys;

  [[nodiscard]] auto version() const -> std::int64_t;
};

/// @brief Handles account_closed and submission.graded events for bank mastery ratings.
[[nodiscard]] auto handle_bank_domain_event(cms::db::PgPool& pool, BankCache* cache,
                                            const cms::bus::NatsMessage& message) -> Result<void>;

/// @brief Handles snapshot.updated and cache.invalidate control events.
[[nodiscard]] auto handle_bank_control_event(BankLiveConfig& live, BankCache* cache,
                                             const cms::bus::NatsMessage& message) -> Result<void>;

}  // namespace cms::bank
