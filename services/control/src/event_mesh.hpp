#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::control {

inline constexpr std::string_view CONTROL_DOMAIN_DURABLE = "domain-event-control";
inline constexpr std::string_view CONTROL_CONFIG_WATCHER_PREFIX =
    "service-config-watcher-control-";
inline constexpr std::string_view CONTROL_DOMAIN_DLQ_SUBJECT = "cms.dlq.domain.events";
inline constexpr std::string_view CONTROL_EVENTS_DLQ_SUBJECT = "cms.dlq.control.events";

/// @brief Instance suffix for the per-instance config watcher durable name.
/// @param lookup Environment lookup; system environment when empty.
/// @return Sanitized instance identifier (CMS_INSTANCE_ID, else hostname, else "default").
[[nodiscard]] auto control_instance_name(const cms::rpc::EnvLookup& lookup = {}) -> std::string;

/// @brief Options for the durable `domain-event-control` consumer on CMS_DOMAIN_EVENTS.
[[nodiscard]] auto control_domain_consumer_options() -> cms::bus::PullConsumerOptions;

/// @brief Options for the `service-config-watcher-control-<instance>` consumer on CMS_CONTROL_EVENTS.
[[nodiscard]] auto control_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions;

/// @brief Live configuration metadata updated from cms.control.snapshot.updated events.
struct ControlLiveConfig {
  mutable std::mutex mutex;
  std::int64_t active_version{0};
  std::string snapshot_digest;
  std::vector<std::string> changed_keys;

  [[nodiscard]] auto version() const -> std::int64_t;
};

/// @brief Handles domain events consumed by control with explicit payload validation.
[[nodiscard]] auto handle_control_domain_event(const cms::bus::NatsMessage& message) -> Result<void>;

/// @brief Applies snapshot.updated and cache.invalidate control events.
[[nodiscard]] auto handle_control_control_event(ControlLiveConfig& live,
                                                const cms::bus::NatsMessage& message)
    -> Result<void>;

}  // namespace cms::control
