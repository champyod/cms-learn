#include "event_mesh.hpp"

#include <array>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <unistd.h>

#include <cms/v1/auth.pb.h>
#include <cms/v1/control.pb.h>

namespace cms::control {
namespace {

constexpr std::int64_t DOMAIN_ACK_WAIT_NS = 30'000'000'000LL;
constexpr std::int64_t CONTROL_ACK_WAIT_NS = 10'000'000'000LL;
constexpr std::int32_t DOMAIN_MAX_DELIVER = 10;
constexpr std::int32_t CONTROL_MAX_DELIVER = 10;
constexpr std::int32_t DEFAULT_BATCH_SIZE = 16;
constexpr std::int32_t DEFAULT_PULL_EXPIRES_MS = 1000;
constexpr std::size_t MAX_INSTANCE_BYTES = 64;

auto env_value(const cms::rpc::EnvLookup& lookup, std::string_view name)
    -> std::optional<std::string> {
  if (lookup) {
    auto value = lookup(name);
    return (value && !value->empty()) ? value : std::nullopt;
  }
  const std::string key{name};
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::nullopt;
  }
  return std::string(raw);
}

auto hostname_text() -> std::string {
  std::array<char, 256> buffer{};
  if (gethostname(buffer.data(), buffer.size() - 1) != 0) {
    return {};
  }
  return std::string{buffer.data()};
}

auto sanitize_instance(std::string_view raw) -> std::string {
  std::string out;
  out.reserve(raw.size());
  for (const char ch : raw) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (allowed) {
      out.push_back(ch);
    } else if (!out.empty() && out.back() != '-') {
      out.push_back('-');
    }
    if (out.size() >= MAX_INSTANCE_BYTES) {
      break;
    }
  }
  while (!out.empty() && out.back() == '-') {
    out.pop_back();
  }
  return out.empty() ? std::string{"default"} : out;
}

auto is_uuid_text(std::string_view text) noexcept -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') {
        return false;
      }
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                 (ch >= 'A' && ch <= 'F'))) {
      return false;
    }
  }
  return true;
}

template <class Message>
auto parse_message(const cms::bus::NatsMessage& message, Message& out) -> bool {
  if (message.payload.empty() ||
      message.payload.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  return out.ParseFromArray(message.payload.data(), static_cast<int>(message.payload.size()));
}

}  // namespace

auto control_instance_name(const cms::rpc::EnvLookup& lookup) -> std::string {
  if (auto instance = env_value(lookup, "CMS_INSTANCE_ID")) {
    return sanitize_instance(*instance);
  }
  return sanitize_instance(hostname_text());
}

auto control_domain_consumer_options() -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_DOMAIN_EVENTS",
      .durable = std::string{CONTROL_DOMAIN_DURABLE},
      .filter_subject = "cms.domain.>",
      .dlq_subject = std::string{CONTROL_DOMAIN_DLQ_SUBJECT},
      .deliver_policy = "all",
      .max_deliver = DOMAIN_MAX_DELIVER,
      .ack_wait_ns = DOMAIN_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = DEFAULT_PULL_EXPIRES_MS,
  };
}

auto control_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_CONTROL_EVENTS",
      .durable = std::string{CONTROL_CONFIG_WATCHER_PREFIX} + std::string{instance},
      .filter_subject = "cms.control.>",
      .dlq_subject = std::string{CONTROL_EVENTS_DLQ_SUBJECT},
      .deliver_policy = "last_per_subject",
      .max_deliver = CONTROL_MAX_DELIVER,
      .ack_wait_ns = CONTROL_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = DEFAULT_PULL_EXPIRES_MS,
  };
}

auto ControlLiveConfig::version() const -> std::int64_t {
  const auto lock = std::lock_guard{mutex};
  return active_version;
}

auto handle_control_domain_event(const cms::bus::NatsMessage& message) -> Result<void> {
  if (message.subject == "cms.domain.auth.account_closed") {
    cms::v1::AccountClosedEvent event;
    if (!parse_message(message, event) || event.principal_id().empty() ||
        !is_uuid_text(event.principal_id())) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "AccountClosedEvent principal_id is missing or malformed"));
    }
    // Control holds no per-actor tables: auth owns the tombstone and this consumer decodes and
    // validates the erasure event before acknowledging it on the durable domain-event-control lane.
    return {};
  }
  return {};
}

auto handle_control_control_event(ControlLiveConfig& live, const cms::bus::NatsMessage& message)
    -> Result<void> {
  if (message.subject == "cms.control.snapshot.updated") {
    cms::v1::ControlSnapshotEvent event;
    if (!parse_message(message, event)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "ControlSnapshotEvent payload is malformed"));
    }
    if (event.active_version() <= 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "control snapshot version must be positive"));
    }
    const auto lock = std::lock_guard{live.mutex};
    if (event.active_version() > live.active_version) {
      live.active_version = event.active_version();
      live.snapshot_digest = event.snapshot_digest_sha256();
      live.changed_keys.assign(event.changed_keys().begin(), event.changed_keys().end());
    }
    return {};
  }
  if (message.subject == "cms.control.cache.invalidate") {
    cms::v1::CacheInvalidateEvent event;
    if (!parse_message(message, event) || event.namespace_().empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "CacheInvalidateEvent namespace is missing or malformed"));
    }
    return {};
  }
  return {};
}

}  // namespace cms::control
