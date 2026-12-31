#include "live_common.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/v1/judge.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::string_view JUDGE_STREAM = "CMS_JUDGE_EVENTS";
constexpr std::string_view JUDGE_SUBJECT_FILTER = "cms.judge.events.submission.>";
constexpr std::string_view JUDGE_TOPIC_PREFIX = "cms.judge.events.submission.";
constexpr std::int32_t PULL_BATCH_SIZE = 64;
constexpr std::int32_t PULL_EXPIRES_MS = 500;
constexpr auto ERROR_BACKOFF = std::chrono::milliseconds(200);

JudgeStreamEvent map_judge_event(std::string topic, const cms::v1::JudgeEvent& event) {
  JudgeStreamEvent out;
  out.topic = std::move(topic);
  out.job_id = event.job_id();
  out.submission_id = event.submission_id();
  out.run_id = event.run_id();
  out.event_seq = event.event_seq();
  out.event_kind = judge_event_kind_token(event.event_kind());
  out.test_ordinal = event.test_ordinal();
  out.verdict = verdict_token(event.verdict());
  out.time_ms = event.time_ms();
  out.memory_kb = event.memory_kb();
  out.message = event.message();
  out.score = event.total_score();
  out.max_score = event.max_score();
  return out;
}

class NatsJudgeEventSource final : public JudgeEventSource {
 public:
  NatsJudgeEventSource(std::shared_ptr<cms::bus::ConsumerTransport> transport,
                       std::string durable)
      : transport_(std::move(transport)) {
    options_.stream = std::string(JUDGE_STREAM);
    options_.durable = std::move(durable);
    options_.filter_subject = std::string(JUDGE_SUBJECT_FILTER);
    options_.max_deliver = 8;
    options_.ack_wait_ns = 15'000'000'000LL;
    options_.batch_size = PULL_BATCH_SIZE;
    options_.pull_expires_ms = PULL_EXPIRES_MS;
    options_.deliver_policy = "new";
    worker_ = std::thread([this]() { run(); });
  }

  ~NatsJudgeEventSource() override {
    stop_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  std::uint64_t subscribe(const std::string& topic, const std::string& submission_id,
                          const SessionActor& actor, std::int64_t after_event_seq,
                          Callback callback) override {
    static_cast<void>(submission_id);
    static_cast<void>(actor);
    static_cast<void>(after_event_seq);
    if (topic.empty() || !callback) {
      return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) {
      return 0;
    }
    const std::uint64_t id = next_id_++;
    subscriptions_[topic].push_back(Subscription{id, std::move(callback)});
    return id;
  }

  void unsubscribe(std::uint64_t subscription_id) override {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = subscriptions_.begin(); it != subscriptions_.end();) {
      auto& entries = it->second;
      for (auto entry = entries.begin(); entry != entries.end(); ++entry) {
        if (entry->id == subscription_id) {
          entries.erase(entry);
          break;
        }
      }
      if (entries.empty()) {
        it = subscriptions_.erase(it);
      } else {
        ++it;
      }
    }
  }

 private:
  struct Subscription {
    std::uint64_t id;
    Callback callback;
  };

  void run() {
    bool consumer_ready = false;
    while (!stop_.load()) {
      if (!consumer_ready) {
        if (!transport_->ensure_consumer(options_).has_value()) {
          sleep_backoff();
          continue;
        }
        consumer_ready = true;
      }
      auto batch = transport_->pull_batch(options_);
      if (!batch.has_value()) {
        consumer_ready = false;
        sleep_backoff();
        continue;
      }
      for (const cms::bus::NatsMessage& message : *batch) {
        dispatch(message);
        static_cast<void>(transport_->ack(message.reply_subject));
      }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    subscriptions_.clear();
  }

  void dispatch(const cms::bus::NatsMessage& message) {
    if (message.subject.rfind(std::string(JUDGE_TOPIC_PREFIX), 0) != 0) {
      return;
    }
    cms::v1::JudgeEvent event;
    if (message.payload.empty() ||
        !event.ParseFromArray(message.payload.data(), static_cast<int>(message.payload.size()))) {
      return;
    }
    const JudgeStreamEvent mapped = map_judge_event(message.subject, event);
    if (mapped.event_kind.empty()) {
      return;
    }
    std::vector<Callback> targets;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = subscriptions_.find(message.subject);
      if (found == subscriptions_.end()) {
        return;
      }
      for (const Subscription& subscription : found->second) {
        targets.push_back(subscription.callback);
      }
    }
    for (const Callback& callback : targets) {
      try {
        callback(mapped);
      } catch (...) {
        continue;
      }
    }
  }

  void sleep_backoff() const {
    const auto deadline = std::chrono::steady_clock::now() + ERROR_BACKOFF;
    while (!stop_.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }

  std::shared_ptr<cms::bus::ConsumerTransport> transport_;
  cms::bus::PullConsumerOptions options_;
  std::thread worker_;
  std::atomic<bool> stop_{false};
  std::mutex mutex_;
  bool stopping_{false};
  std::uint64_t next_id_{1};
  std::map<std::string, std::vector<Subscription>> subscriptions_;
};

}  // namespace

std::shared_ptr<JudgeEventSource> make_nats_judge_source(
    std::shared_ptr<cms::bus::ConsumerTransport> transport, std::string durable) {
  return std::make_shared<NatsJudgeEventSource>(std::move(transport), std::move(durable));
}

}  // namespace cms::gateway::live_detail
