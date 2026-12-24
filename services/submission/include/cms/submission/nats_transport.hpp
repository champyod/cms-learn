#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>
#include <cms/submission/nats_wire.hpp>

namespace cms::submission {

/// @brief Concrete NATS Core publisher used by the submission outbox relay.
class NatsBusPublisher final : public cms::bus::BusPublisher {
 public:
  explicit NatsBusPublisher(NatsConfig config);
  ~NatsBusPublisher() override;
  NatsBusPublisher(const NatsBusPublisher&) = delete;
  auto operator=(const NatsBusPublisher&) -> NatsBusPublisher& = delete;

  [[nodiscard]] auto publish(
      std::string_view subject,
      std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> payload) -> Result<void> override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// @brief One raw NATS message delivered to a JetStream consumer.
struct NatsMessage {
  std::string subject;
  std::string reply_subject;
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::uint8_t> payload;
};

/// @brief Durable JetStream pull consumer streaming judge events into the handler.
///
/// Uses the durable name from streams.json (`judge-events-submission`) so events published while
/// the service was down are replayed and acknowledged only after the handler succeeds. Poison
/// events (malformed or missing state) and messages at the max-delivery limit are published to
/// CMS_DLQ before being acknowledged; a single rejected message never stops the consumer.
class NatsJudgeEventConsumer {
 public:
  using Handler = std::function<Result<void>(const NatsMessage&)>;

  struct Options {
    std::string stream{"CMS_JUDGE_EVENTS"};
    std::string durable{"judge-events-submission"};
    std::string filter_subject{"cms.judge.events.submission.>"};
    std::string dlq_subject{"cms.dlq.judge.events"};
    std::size_t batch_size{8};
    int pull_expires_ms{1000};
    std::int32_t max_deliver{8};
  };

  NatsJudgeEventConsumer(NatsConfig config, Options options, Handler handler);
  ~NatsJudgeEventConsumer();
  NatsJudgeEventConsumer(const NatsJudgeEventConsumer&) = delete;
  auto operator=(const NatsJudgeEventConsumer&) -> NatsJudgeEventConsumer& = delete;

  /// @brief Runs the pull loop until stop() is called; reconnects with bounded backoff.
  [[nodiscard]] auto run() -> Result<void>;
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cms::submission
