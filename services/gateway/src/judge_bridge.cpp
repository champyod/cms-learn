#include <cms/gateway/judge_bridge.hpp>

#include <string>
#include <utility>
#include <vector>

#include <cms/gateway/api.hpp>
#include <cms/gateway/json.hpp>

namespace cms::gateway {
namespace {

constexpr std::string_view RUNNING_STATE = "running";
constexpr std::string_view FINISHED_STATE = "finished";
constexpr std::string_view FAILED_STATE = "failed";
constexpr std::size_t MAX_RECENT_EVENTS = 1024;

std::string event_name_for(std::string_view kind) {
  if (kind == "test_finished") {
    return "test";
  }
  if (kind == "subtask_finished") {
    return "subtask";
  }
  if (kind == "run_finished") {
    return "run";
  }
  if (kind == "system_failed") {
    return "system_failed";
  }
  if (kind == "compiling" || kind == "compiled") {
    return std::string(kind);
  }
  return {};
}

std::string run_event_json(std::string_view run_state, const JudgeStreamEvent& event) {
  JsonWriter writer;
  writer.begin_object();
  writer.key("run_state").string(run_state);
  writer.key("verdict").string(event.verdict);
  writer.key("score").raw(std::to_string(event.score));
  writer.key("max_score").raw(std::to_string(event.max_score));
  writer.end_object();
  return writer.str();
}

std::string state_event_json(std::string_view run_state, const JudgeStreamEvent& event) {
  if (event.event_kind == "system_failed") {
    JsonWriter writer;
    writer.begin_object();
    writer.key("run_state").string(run_state);
    writer.key("message").string(event.message);
    writer.end_object();
    return writer.str();
  }
  JsonWriter writer;
  writer.begin_object();
  writer.key("run_state").string(run_state);
  writer.end_object();
  return writer.str();
}

}  // namespace

JudgeEventBridge::JudgeEventBridge(JudgeStreamHub& hub, std::shared_ptr<JudgeEventSource> source)
    : state_(std::make_shared<State>()), source_(std::move(source)) {
  state_->hub = &hub;
}

JudgeEventBridge::~JudgeEventBridge() { stop(); }

std::optional<SseEvent> JudgeEventBridge::to_sse_event(const JudgeStreamEvent& event) {
  const std::string name = event_name_for(event.event_kind);
  if (name.empty()) {
    return std::nullopt;
  }
  SseEvent frame;
  frame.event = name;
  frame.seq = event.event_seq;
  if (!event.job_id.empty() && event.event_seq > 0) {
    frame.id = event.job_id + ":" + std::to_string(event.event_seq);
  }
  if (event.event_kind == "test_finished") {
    const TestCaseResult result{event.test_ordinal, event.verdict, event.time_ms, event.memory_kb,
                                event.message};
    frame.data = api::judge_test_event_json(result, RUNNING_STATE);
    return frame;
  }
  if (event.event_kind == "run_finished") {
    const std::string_view state =
        event.verdict == "system_failed" ? FAILED_STATE : FINISHED_STATE;
    frame.data = run_event_json(state, event);
    return frame;
  }
  if (event.event_kind == "system_failed") {
    frame.data = state_event_json(FAILED_STATE, event);
    return frame;
  }
  frame.data = state_event_json(RUNNING_STATE, event);
  return frame;
}

void JudgeEventBridge::watch(const std::string& topic, const std::string& submission_id,
                             const SessionActor& actor, std::int64_t after_event_seq) {
  if (topic.empty() || !source_) {
    return;
  }
  std::vector<JudgeStreamEvent> replay;
  bool needs_subscribe = false;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->stopped) {
      return;
    }
    const auto existing = state_->active.find(topic);
    if (existing != state_->active.end()) {
      for (const JudgeStreamEvent& event : existing->second.recent) {
        if (event.event_seq > after_event_seq) {
          replay.push_back(event);
        }
      }
    } else {
      state_->active.emplace(topic, Active{0, {}});
      needs_subscribe = true;
    }
  }
  if (!replay.empty()) {
    JudgeStreamHub* hub = nullptr;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      if (!state_->stopped) {
        hub = state_->hub;
      }
    }
    if (hub != nullptr) {
      for (const JudgeStreamEvent& event : replay) {
        auto frame = to_sse_event(event);
        if (frame.has_value()) {
          hub->publish(topic, *frame);
        }
      }
    }
  }
  if (!needs_subscribe) {
    return;
  }
  auto source = source_;
  auto state = state_;
  const std::uint64_t subscription = source->subscribe(
      topic, submission_id, actor, after_event_seq < 0 ? 0 : after_event_seq,
      [state, topic](const JudgeStreamEvent& event) {
        if (event.topic.empty() || event.topic != topic) {
          return;
        }
        JudgeStreamHub* hub = nullptr;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (state->stopped || state->hub == nullptr) {
            return;
          }
          const auto it = state->active.find(topic);
          if (it == state->active.end()) {
            return;
          }
          if (event.event_seq > 0 && !it->second.recent.empty() &&
              event.event_seq <= it->second.recent.back().event_seq) {
            return;
          }
          it->second.recent.push_back(event);
          if (it->second.recent.size() > MAX_RECENT_EVENTS) {
            it->second.recent.pop_front();
          }
          hub = state->hub;
        }
        auto frame = to_sse_event(event);
        if (frame.has_value()) {
          hub->publish(topic, *frame);
        }
      });
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto it = state_->active.find(topic);
  if (it == state_->active.end() || state_->stopped) {
    source->unsubscribe(subscription);
    return;
  }
  it->second.subscription_id = subscription;
}

void JudgeEventBridge::tick() {
  std::vector<std::uint64_t> stale;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    for (auto it = state_->active.begin(); it != state_->active.end();) {
      if (state_->hub == nullptr || state_->hub->topic_streams(it->first) == 0) {
        stale.push_back(it->second.subscription_id);
        it = state_->active.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (const std::uint64_t subscription : stale) {
    if (source_) {
      source_->unsubscribe(subscription);
    }
  }
}

void JudgeEventBridge::stop() {
  std::vector<std::uint64_t> subscriptions;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->stopped) {
      return;
    }
    state_->stopped = true;
    state_->hub = nullptr;
    for (const auto& [topic, active] : state_->active) {
      static_cast<void>(topic);
      subscriptions.push_back(active.subscription_id);
    }
    state_->active.clear();
  }
  for (const std::uint64_t subscription : subscriptions) {
    if (source_) {
      source_->unsubscribe(subscription);
    }
  }
}

}  // namespace cms::gateway
