#include <cms/judge/heartbeat.hpp>

#include <chrono>
#include <cstdint>
#include <utility>

#include <cms/bus/nats_bus.hpp>

namespace cms::judge::nsjail {

auto make_heartbeat_plan(std::int64_t ack_wait_ns) -> Result<HeartbeatPlan> {
  auto interval = cms::bus::heartbeat_interval_ns(ack_wait_ns);
  if (!interval.has_value()) {
    return std::unexpected(interval.error());
  }
  return HeartbeatPlan{.ack_wait_ns = ack_wait_ns, .interval_ns = *interval};
}

InProgressHeartbeat::InProgressHeartbeat(HeartbeatPlan plan, Extend extend, Clock clock)
    : plan_(plan), extend_(std::move(extend)), clock_(std::move(clock)), last_(clock_()) {}

auto InProgressHeartbeat::tick() -> Result<bool> {
  if (!extend_ || !clock_ || plan_.interval_ns <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "heartbeat callback, clock, and interval are required"));
  }
  const auto now = clock_();
  const auto elapsed = now - last_;
  if (elapsed < std::chrono::nanoseconds{plan_.interval_ns}) {
    return false;
  }
  auto extended = extend_();
  if (!extended.has_value()) {
    return std::unexpected(extended.error());
  }
  last_ = now;
  ++extensions_;
  return true;
}

auto InProgressHeartbeat::plan() const noexcept -> const HeartbeatPlan& {
  return plan_;
}

auto InProgressHeartbeat::extensions() const noexcept -> std::int64_t {
  return extensions_;
}

}  // namespace cms::judge::nsjail
