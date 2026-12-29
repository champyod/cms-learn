#include <cms/submission/judge_stream.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace cms::submission {
namespace {

auto history_key(const cms::judge::wire::JudgeEvent& event) -> const std::string& {
  return event.run_id.empty() ? event.job_id : event.run_id;
}

auto run_matches(const std::string& subscribed_run, const cms::judge::wire::JudgeEvent& event)
    -> bool {
  if (subscribed_run.empty()) {
    return true;
  }
  return event.run_id == subscribed_run || (event.run_id.empty() && event.job_id == subscribed_run);
}

}  // namespace

JudgeEventStreamHub::JudgeEventStreamHub(std::size_t history_limit, std::size_t max_history_runs,
                                         std::chrono::milliseconds history_ttl)
    : history_limit_(history_limit == 0 ? 1 : history_limit),
      max_history_runs_(max_history_runs == 0 ? 1 : max_history_runs),
      history_ttl_(history_ttl.count() <= 0 ? std::chrono::milliseconds{1} : history_ttl) {}

auto JudgeEventStreamHub::matches(const Subscriber& subscriber,
                                  const cms::judge::wire::JudgeEvent& event) const -> bool {
  if (event.submission_id != subscriber.submission_id) {
    return false;
  }
  if (!run_matches(subscriber.run_id, event)) {
    return false;
  }
  return event.event_seq <= 0 || event.event_seq > subscriber.last_seq;
}

void JudgeEventStreamHub::prune_history_locked(std::chrono::steady_clock::time_point now) {
  for (auto it = history_.begin(); it != history_.end();) {
    if (now - it->second.last_used >= history_ttl_) {
      it = history_.erase(it);
    } else {
      ++it;
    }
  }
}

void JudgeEventStreamHub::evict_run_lru_locked() {
  while (history_.size() > max_history_runs_) {
    auto oldest = history_.begin();
    for (auto it = history_.begin(); it != history_.end(); ++it) {
      if (it->second.last_used < oldest->second.last_used) {
        oldest = it;
      }
    }
    history_.erase(oldest);
  }
}

void JudgeEventStreamHub::publish(const cms::judge::wire::JudgeEvent& event) {
  const auto now = std::chrono::steady_clock::now();
  auto lock = std::lock_guard{mutex_};
  prune_history_locked(now);
  auto& history = history_[history_key(event)];
  history.last_used = now;
  history.events.push_back(event);
  while (history.events.size() > history_limit_) {
    history.events.pop_front();
  }
  evict_run_lru_locked();
  for (auto& [id, subscriber] : subscribers_) {
    (void)id;
    if (!matches(subscriber, event)) {
      continue;
    }
    if (subscriber.queue.size() >= JUDGE_STREAM_QUEUE_EVENTS) {
      subscriber.queue.pop_front();
    }
    subscriber.queue.push_back(event);
    if (event.event_seq > subscriber.last_seq) {
      subscriber.last_seq = event.event_seq;
    }
  }
  condition_.notify_all();
}

auto JudgeEventStreamHub::open(std::string submission_id, std::string run_id,
                               std::int64_t after_event_seq) -> std::uint64_t {
  auto lock = std::lock_guard{mutex_};
  const auto now = std::chrono::steady_clock::now();
  prune_history_locked(now);
  auto subscriber = Subscriber{
      .submission_id = std::move(submission_id),
      .run_id = std::move(run_id),
      .last_seq = after_event_seq,
      .queue = {},
  };
  if (after_event_seq > 0) {
    const auto found = history_.find(subscriber.run_id);
    if (found != history_.end()) {
      found->second.last_used = now;
      for (const auto& event : found->second.events) {
        if (event.event_seq > after_event_seq && event.submission_id == subscriber.submission_id) {
          subscriber.queue.push_back(event);
          if (event.event_seq > subscriber.last_seq) {
            subscriber.last_seq = event.event_seq;
          }
        }
      }
    }
  }
  const auto id = next_subscription_++;
  subscribers_.emplace(id, std::move(subscriber));
  condition_.notify_all();
  return id;
}

void JudgeEventStreamHub::close(std::uint64_t subscription_id) {
  {
    auto lock = std::lock_guard{mutex_};
    subscribers_.erase(subscription_id);
  }
  condition_.notify_all();
}

void JudgeEventStreamHub::close_all() {
  {
    auto lock = std::lock_guard{mutex_};
    subscribers_.clear();
  }
  condition_.notify_all();
}

auto JudgeEventStreamHub::is_subscribed(std::uint64_t subscription_id) const -> bool {
  auto lock = std::lock_guard{mutex_};
  return subscribers_.contains(subscription_id);
}

auto JudgeEventStreamHub::next(std::uint64_t subscription_id, int timeout_ms)
    -> std::optional<cms::judge::wire::JudgeEvent> {
  auto lock = std::unique_lock{mutex_};
  const auto ready = [&] {
    const auto found = subscribers_.find(subscription_id);
    return found == subscribers_.end() || !found->second.queue.empty();
  };
  if (!condition_.wait_for(lock, std::chrono::milliseconds(timeout_ms), ready)) {
    return std::nullopt;
  }
  const auto found = subscribers_.find(subscription_id);
  if (found == subscribers_.end() || found->second.queue.empty()) {
    return std::nullopt;
  }
  auto event = std::move(found->second.queue.front());
  found->second.queue.pop_front();
  return event;
}

auto JudgeEventStreamHub::subscriber_count() const -> std::size_t {
  auto lock = std::lock_guard{mutex_};
  return subscribers_.size();
}

auto JudgeEventStreamHub::history_run_count() const -> std::size_t {
  auto lock = std::lock_guard{mutex_};
  return history_.size();
}

auto JudgeEventStreamHub::history_event_count() const -> std::size_t {
  auto lock = std::lock_guard{mutex_};
  auto total = std::size_t{0};
  for (const auto& [run, run_history] : history_) {
    (void)run;
    total += run_history.events.size();
  }
  return total;
}

auto JudgeEventStreamHub::last_sequence(std::string_view submission_id,
                                        std::string_view run_id) const -> std::int64_t {
  auto lock = std::lock_guard{mutex_};
  const auto found = history_.find(std::string{run_id});
  if (found == history_.end()) {
    return 0;
  }
  const auto now = std::chrono::steady_clock::now();
  for (auto it = found->second.events.rbegin(); it != found->second.events.rend(); ++it) {
    if (now - found->second.last_used < history_ttl_ && it->submission_id == submission_id &&
        it->event_seq > 0) {
      return it->event_seq;
    }
  }
  return 0;
}

}  // namespace cms::submission
