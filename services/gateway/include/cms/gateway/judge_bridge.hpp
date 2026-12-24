#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/sse.hpp>

namespace cms::gateway {

/// @brief One judge progress event delivered by a live event source.
struct JudgeStreamEvent {
  std::string topic;
  std::string job_id;
  std::string submission_id;
  std::string run_id;
  std::int64_t event_seq{0};
  std::string event_kind;
  std::int32_t test_ordinal{0};
  std::string verdict;
  std::int64_t time_ms{0};
  std::int64_t memory_kb{0};
  std::string message;
  double score{0.0};
  double max_score{0.0};
};

/// @brief Source of live judge events per submission stream topic.
class JudgeEventSource {
 public:
  using Callback = std::function<void(const JudgeStreamEvent&)>;
  virtual ~JudgeEventSource() = default;

  /// @brief Starts delivering events for one submission topic and returns a subscription id.
  /// @param after_event_seq Highest already-delivered sequence; zero starts from the live head.
  virtual std::uint64_t subscribe(const std::string& topic, const std::string& submission_id,
                                  const SessionActor& actor, std::int64_t after_event_seq,
                                  Callback callback) = 0;

  /// @brief Requests stop of one subscription without blocking the caller.
  virtual void unsubscribe(std::uint64_t subscription_id) = 0;
};

/// @brief Bridges a judge event source into the SSE hub with topic lifecycle and dedupe.
class JudgeEventBridge {
 public:
  JudgeEventBridge(JudgeStreamHub& hub, std::shared_ptr<JudgeEventSource> source);
  ~JudgeEventBridge();
  JudgeEventBridge(const JudgeEventBridge&) = delete;
  JudgeEventBridge& operator=(const JudgeEventBridge&) = delete;

  /// @brief Starts a source subscription for a topic with an active stream; idempotent per topic.
  void watch(const std::string& topic, const std::string& submission_id,
             const SessionActor& actor, std::int64_t after_event_seq = 0);

  /// @brief Drops source subscriptions whose SSE streams have ended.
  void tick();

  /// @brief Stops every source subscription.
  void stop();

  /// @brief Maps one judge event to an SSE frame, or nullopt for events the browser does not show.
  [[nodiscard]] static std::optional<SseEvent> to_sse_event(const JudgeStreamEvent& event);

 private:
  struct Active {
    std::uint64_t subscription_id{0};
    std::int64_t last_seq{0};
    std::uint64_t generation{0};
  };

  struct State {
    std::mutex mutex;
    bool stopped{false};
    JudgeStreamHub* hub{nullptr};
    std::uint64_t next_generation{1};
    std::unordered_map<std::string, Active> active;
  };

  std::shared_ptr<State> state_;
  std::shared_ptr<JudgeEventSource> source_;
};

}  // namespace cms::gateway
