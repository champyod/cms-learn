#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include <cms/error.hpp>

namespace cms::judge::nsjail {

/// @brief JetStream ack-wait and the derived InProgress heartbeat interval.
struct HeartbeatPlan {
  std::int64_t ack_wait_ns{0};
  std::int64_t interval_ns{0};
};

/// @brief Validates the ack wait and derives the heartbeat interval as `ack_wait / 3`.
/// @param ack_wait_ns JetStream consumer ack wait in nanoseconds (>= 3).
/// @return Plan or `invalid_argument`.
[[nodiscard]] auto make_heartbeat_plan(std::int64_t ack_wait_ns) -> Result<HeartbeatPlan>;

/// @brief Schedules periodic InProgress ack extensions on a monotonic clock.
class InProgressHeartbeat {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;
  using Extend = std::function<Result<void>()>;

  /// @brief Creates a heartbeat that extends the lease every `plan.interval_ns`.
  /// @param plan Validated heartbeat plan.
  /// @param extend Callback that publishes the JetStream InProgress extension.
  /// @param clock Monotonic clock source.
  InProgressHeartbeat(HeartbeatPlan plan, Extend extend, Clock clock);

  /// @brief Extends the lease when the interval elapsed since the previous extension or construction.
  /// @return True when an extension ran, false when nothing was due, or the callback's error.
  [[nodiscard]] auto tick() -> Result<bool>;

  /// @brief Returns the configured plan.
  /// @return Ack-wait and interval.
  [[nodiscard]] auto plan() const noexcept -> const HeartbeatPlan&;

  /// @brief Returns the number of successful extensions.
  /// @return Extension count.
  [[nodiscard]] auto extensions() const noexcept -> std::int64_t;

 private:
  HeartbeatPlan plan_;
  Extend extend_;
  Clock clock_;
  std::chrono::steady_clock::time_point last_;
  std::int64_t extensions_{0};
};

}  // namespace cms::judge::nsjail
