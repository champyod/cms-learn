#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::control {

inline constexpr std::string_view CONTROL_OUTBOX_STREAM = "CMS_CONTROL_EVENTS";

/// @brief Loaded NATS JetStream relay configuration for the control outbox worker.
struct OutboxRelayConfig {
  cms::bus::NatsClientConfig nats;
  cms::bus::RelayPolicy policy;
  std::int32_t batch_size{32};
  std::int32_t poll_interval_ms{1000};
};

/// @brief Loads NATS TLS and relay settings from the shared CMS_* environment.
/// @param lookup Environment lookup; system environment when empty.
/// @return Validated relay configuration or invalid_argument naming the bad env var.
[[nodiscard]] auto load_outbox_relay_config(const cms::rpc::EnvLookup& lookup = {})
    -> Result<OutboxRelayConfig>;

/// @brief Builds the transactional outbox adapter backed by OutboxStore queries.
/// @param pool Control database pool.
/// @param stream_name JetStream stream used for dead-letter routing.
/// @return Callback adapter consumed by core::OutboxRelay.
[[nodiscard]] auto make_outbox_store_adapter(std::shared_ptr<db::PgPool> pool,
                                             std::string_view stream_name)
    -> cms::bus::OutboxStoreAdapter;

}  // namespace cms::control
