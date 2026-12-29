#include "live_common.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <cms/bus/nats_bus.hpp>
#include <cms/gateway/task_cache.hpp>
#include <cms/v1/control.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::string_view CONTROL_STREAM = "CMS_CONTROL_EVENTS";
constexpr std::string_view CONTROL_FILTER = "cms.control.cache.invalidate";
constexpr std::int32_t PULL_BATCH_SIZE = 16;
constexpr std::int32_t PULL_EXPIRES_MS = 500;
constexpr auto ERROR_BACKOFF = std::chrono::milliseconds(200);

}  // namespace

struct ControlInvalidationWatcher::Impl {
  Impl(std::shared_ptr<cms::bus::ConsumerTransport> transport_in, std::string durable,
       std::shared_ptr<TaskMetadataCache> cache_in)
      : transport(std::move(transport_in)), cache(std::move(cache_in)) {
    options.stream = std::string(CONTROL_STREAM);
    options.durable = std::move(durable);
    options.filter_subject = std::string(CONTROL_FILTER);
    options.max_deliver = 5;
    options.ack_wait_ns = 10'000'000'000LL;
    options.batch_size = PULL_BATCH_SIZE;
    options.pull_expires_ms = PULL_EXPIRES_MS;
    options.deliver_policy = "new";
  }

  ~Impl() {
    stop.store(true);
    if (worker.joinable()) {
      worker.join();
    }
  }

  void start() { worker = std::thread([this]() { run(); }); }

  void run() {
    bool consumer_ready = false;
    while (!stop.load()) {
      if (!consumer_ready) {
        if (!transport->ensure_consumer(options).has_value()) {
          sleep_backoff();
          continue;
        }
        consumer_ready = true;
      }
      auto batch = transport->pull_batch(options);
      if (!batch.has_value()) {
        consumer_ready = false;
        sleep_backoff();
        continue;
      }
      for (const cms::bus::NatsMessage& message : *batch) {
        apply(message);
        static_cast<void>(transport->ack(message.reply_subject));
      }
    }
  }

  void apply(const cms::bus::NatsMessage& message) {
    cms::v1::CacheInvalidateEvent event;
    if (message.payload.empty() ||
        !event.ParseFromArray(message.payload.data(), static_cast<int>(message.payload.size()))) {
      return;
    }
    const std::string ns = event.namespace_();
    if (!ns.empty() && ns != TaskMetadataCache::NAMESPACE) {
      return;
    }
    if (event.keys().empty()) {
      cache->invalidate_all();
      return;
    }
    for (const std::string& key : event.keys()) {
      cache->invalidate(key);
    }
  }

  void sleep_backoff() const {
    const auto deadline = std::chrono::steady_clock::now() + ERROR_BACKOFF;
    while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }

  std::shared_ptr<cms::bus::ConsumerTransport> transport;
  std::shared_ptr<TaskMetadataCache> cache;
  cms::bus::PullConsumerOptions options;
  std::thread worker;
  std::atomic<bool> stop{false};
};

ControlInvalidationWatcher::ControlInvalidationWatcher(
    std::shared_ptr<cms::bus::ConsumerTransport> transport, std::string durable,
    std::shared_ptr<TaskMetadataCache> cache)
    : impl_(std::make_unique<Impl>(std::move(transport), std::move(durable), std::move(cache))) {
  impl_->start();
}

ControlInvalidationWatcher::~ControlInvalidationWatcher() = default;

}  // namespace cms::gateway::live_detail
