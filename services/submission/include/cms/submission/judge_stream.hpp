#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::submission {

inline constexpr std::size_t JUDGE_STREAM_HISTORY_EVENTS = 256;
inline constexpr std::size_t JUDGE_STREAM_HISTORY_RUNS = 1024;
inline constexpr std::chrono::milliseconds JUDGE_STREAM_HISTORY_TTL = std::chrono::hours(1);
inline constexpr std::size_t JUDGE_STREAM_QUEUE_EVENTS = 1024;

/// @brief In-process fan-out of persisted judge events to gRPC server streams.
///
/// Keeps a bounded replay history per run (per-run event cap, total run cap with LRU eviction,
/// and an idle TTL) so a reconnecting subscriber with `after_event_seq > 0` can replay events it
/// missed before switching to live delivery.
class JudgeEventStreamHub {
 public:
  explicit JudgeEventStreamHub(
      std::size_t history_limit = JUDGE_STREAM_HISTORY_EVENTS,
      std::size_t max_history_runs = JUDGE_STREAM_HISTORY_RUNS,
      std::chrono::milliseconds history_ttl = JUDGE_STREAM_HISTORY_TTL);

  /// @brief Appends @p event to the run history and delivers it to matching subscribers.
  void publish(const cms::judge::wire::JudgeEvent& event);

  /// @brief Registers a subscriber for one submission run.
  /// @param submission_id Submission UUID text.
  /// @param run_id Run UUID text (the judge job id).
  /// @param after_event_seq Replay events with a higher sequence; 0 starts live-only.
  /// @return Subscription id for next()/close().
  [[nodiscard]] auto open(std::string submission_id, std::string run_id,
                          std::int64_t after_event_seq) -> std::uint64_t;

  /// @brief Removes a subscription and wakes a blocked next().
  void close(std::uint64_t subscription_id);

  /// @brief Ends and removes every active subscription, unblocking streaming handlers on shutdown.
  void close_all();

  /// @brief Whether @p subscription_id is still registered.
  [[nodiscard]] auto is_subscribed(std::uint64_t subscription_id) const -> bool;

  /// @brief Waits for the next event for @p subscription_id.
  /// @return Event, or nullopt on timeout or after close().
  [[nodiscard]] auto next(std::uint64_t subscription_id, int timeout_ms)
      -> std::optional<cms::judge::wire::JudgeEvent>;

  /// @brief Number of live subscriptions.
  [[nodiscard]] auto subscriber_count() const -> std::size_t;

  /// @brief Number of runs currently retained in replay history.
  [[nodiscard]] auto history_run_count() const -> std::size_t;

  /// @brief Total events currently retained in replay history.
  [[nodiscard]] auto history_event_count() const -> std::size_t;

  /// @brief Highest retained event sequence for a submission run, or 0 when unavailable.
  [[nodiscard]] auto last_sequence(std::string_view submission_id,
                                   std::string_view run_id) const -> std::int64_t;

 private:
  struct Subscriber {
    std::string submission_id;
    std::string run_id;
    std::int64_t last_seq{0};
    std::deque<cms::judge::wire::JudgeEvent> queue;
  };

  struct RunHistory {
    std::deque<cms::judge::wire::JudgeEvent> events;
    std::chrono::steady_clock::time_point last_used{};
  };

  [[nodiscard]] auto matches(const Subscriber& subscriber,
                             const cms::judge::wire::JudgeEvent& event) const -> bool;

  void prune_history_locked(std::chrono::steady_clock::time_point now);
  void evict_run_lru_locked();

  mutable std::mutex mutex_;
  std::condition_variable condition_;
  std::map<std::string, RunHistory> history_;
  std::map<std::uint64_t, Subscriber> subscribers_;
  std::size_t history_limit_;
  std::size_t max_history_runs_;
  std::chrono::milliseconds history_ttl_;
  std::uint64_t next_subscription_{1};
};

}  // namespace cms::submission
