#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <cms/error.hpp>
#include <cms/judge/worker.hpp>

namespace cms::judge::runtime {

/// @brief Connection parameters parsed from CMS_NATS_URL (nats:// or tls://).
struct NatsConfig {
  std::string host;
  std::string port{"4222"};
  std::string username;
  std::string password;
  std::string client_name{"cms-judge"};
  bool tls{false};
  std::string ca_file;
  std::string cert_file;
  std::string key_file;
};

/// @brief Parses nats:// or tls:// [user:pass@]host[:port] and validates the host and port.
[[nodiscard]] auto parse_nats_url(std::string_view url, std::string_view client_name) -> Result<NatsConfig>;

/// @brief JetStream consumer settings for the `CMS_JUDGE_JOBS` workqueue.
struct JudgeJobConsumerOptions {
  std::string stream{"CMS_JUDGE_JOBS"};
  std::string durable{"judge-workers"};
  std::string filter_subject{"cms.judge.jobs.>"};
  std::int64_t ack_wait_ms{180'000};
  std::int32_t max_deliver{3};
  std::int32_t max_ack_pending{64};
  std::int32_t pull_expires_ms{1'000};
};

/// @brief One JetStream API request: API subject and JSON body.
struct JetStreamApiRequest {
  std::string subject;
  std::string payload;
};

/// @brief Builds the durable consumer create/ensure request for the judge jobs stream.
[[nodiscard]] auto build_job_consumer_request(const JudgeJobConsumerOptions& options)
    -> Result<JetStreamApiRequest>;

/// @brief Durable JetStream pull consumer implementing the worker's MessageStream seam.
class JetStreamJobStream final : public nsjail::MessageStream {
 public:
  JetStreamJobStream(NatsConfig config, JudgeJobConsumerOptions options);
  ~JetStreamJobStream() override;
  JetStreamJobStream(const JetStreamJobStream&) = delete;
  auto operator=(const JetStreamJobStream&) -> JetStreamJobStream& = delete;

  /// @brief Connects, subscribes the inbox, and creates the durable consumer when absent.
  [[nodiscard]] auto connect() -> Result<void>;

  /// @brief Pulls the next job, reconnecting on demand; returns nothing when none is pending.
  [[nodiscard]] auto next_message() -> Result<std::optional<nsjail::StreamMessage>> override;

  /// @brief Acknowledges a processed job.
  [[nodiscard]] auto acknowledge(std::string_view ack_token) -> Result<void> override;

  /// @brief Sends the InProgress heartbeat for a job still being processed.
  [[nodiscard]] auto extend_progress(std::string_view ack_token) -> Result<void> override;

  /// @brief Negative-acknowledges a job whose processing failed so JetStream redelivers it.
  [[nodiscard]] auto negative_acknowledge(std::string_view ack_token) -> Result<void>;

  /// @brief Negative-acknowledges a job with an optional JetStream redelivery delay.
  /// @param ack_token Delivery reply token.
  /// @param delay_ms Delay in milliseconds before redelivery (0 sends immediate `-NAK`).
  [[nodiscard]] auto negative_acknowledge(std::string_view ack_token,
                                          std::int64_t delay_ms) -> Result<void> override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// @brief Core NATS HPUB publisher for `CMS_JUDGE_EVENTS` implementing the EventPublisher seam.
class NatsEventPublisher final : public nsjail::EventPublisher {
 public:
  explicit NatsEventPublisher(NatsConfig config);
  ~NatsEventPublisher() override;
  NatsEventPublisher(const NatsEventPublisher&) = delete;
  auto operator=(const NatsEventPublisher&) -> NatsEventPublisher& = delete;

  /// @brief Connects eagerly so the ready marker reflects a usable publisher connection.
  [[nodiscard]] auto connect() -> Result<void>;

  /// @brief Publishes one event with the headers produced by publish_judge_event unchanged.
  [[nodiscard]] auto publish(const nsjail::PublishedEvent& event) -> Result<void> override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cms::judge::runtime
