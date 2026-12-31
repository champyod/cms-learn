#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <sys/types.h>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/generate/bank.hpp>
#include <cms/generate/judge_client.hpp>
#include <cms/generate/process_supervisor.hpp>
#include <cms/generate/quota.hpp>
#include <cms/generate/wire.hpp>

namespace cms::obs {
class OtlpHttpExporter;
}

namespace cms::generate {

inline constexpr std::string_view GENERATOR_JOB_STREAM = "CMS_GENERATOR_JOBS";
inline constexpr std::string_view GENERATOR_JOB_SUBJECT = "cms.generator.jobs.run";
inline constexpr std::string_view GENERATOR_JOB_PROTO_TYPE = "cms.v1.GeneratorJobCommand";
inline constexpr std::string_view GENERATOR_CANCEL_STREAM = "CMS_GENERATOR_CANCEL";
inline constexpr std::string_view GENERATOR_CANCEL_SUBJECT_PREFIX = "cms.generator.cancel.";
inline constexpr std::string_view GENERATOR_CANCEL_PROTO_TYPE = "cms.v1.GeneratorCancelCommand";
inline constexpr std::string_view GENERATOR_DLQ_SUBJECT = "cms.dlq.generator.jobs";
inline constexpr std::string_view GENERATOR_CANCEL_DLQ_SUBJECT = "cms.dlq.generator.cancel";
inline constexpr std::string_view GENERATOR_DLQ_PROTO_TYPE = "cms.v1.DeadLetterEnvelope";

/// @brief One raw NATS message delivered to the daemon.
struct WireMessage {
  std::string subject;
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::uint8_t> payload;
  std::string reply_subject;
};

/// @brief One JetStream subscription the daemon reads, acknowledges, nacks, and extends.
class MessageStream {
 public:
  virtual ~MessageStream() = default;
  [[nodiscard]] virtual auto next() -> Result<std::optional<WireMessage>> = 0;
  [[nodiscard]] virtual auto acknowledge(const WireMessage& message) -> Result<void> = 0;
  [[nodiscard]] virtual auto nack(const WireMessage& message) -> Result<void> = 0;
  [[nodiscard]] virtual auto in_progress(const WireMessage& message) -> Result<void> = 0;
  virtual void interrupt() {}
};

/// @brief NATS JetStream transport seam: workqueue jobs, broadcast cancellations, and raw publish for DLQ.
class GeneratorTransport {
 public:
  virtual ~GeneratorTransport() = default;
  [[nodiscard]] virtual auto subscribe_jobs() -> Result<std::unique_ptr<MessageStream>> = 0;
  [[nodiscard]] virtual auto subscribe_cancels() -> Result<std::unique_ptr<MessageStream>> = 0;
  [[nodiscard]] virtual auto publish(const WireMessage& message) -> Result<void> = 0;
};

/// @brief The task identity recorded on a job row, used to cross-check a command before charging quota.
struct JobTaskIdentity {
  std::string task_id;
  std::int32_t task_version{0};
};

/// @brief Job state operations the daemon performs in cms_generator.
class JobStateStore {
 public:
  virtual ~JobStateStore() = default;
  [[nodiscard]] virtual auto cancel_job(std::int64_t job_id) -> Result<bool> = 0;
  [[nodiscard]] virtual auto fail_job(std::int64_t job_id) -> Result<bool> = 0;
  [[nodiscard]] virtual auto release_job(std::int64_t job_id, std::string_view worker)
      -> Result<bool> {
    (void)worker;
    return fail_job(job_id);
  }
  [[nodiscard]] virtual auto job_task(std::int64_t job_id) -> Result<std::optional<JobTaskIdentity>> = 0;
  [[nodiscard]] virtual auto job_state(std::int64_t job_id) -> Result<std::optional<std::string>> = 0;
  [[nodiscard]] virtual auto org_llm_calls(std::string_view organization_id) -> Result<std::size_t> = 0;
};

/// @brief PostgreSQL-backed state store for the daemon's claim, cancel, and durable-budget checks.
///
/// The store owns one bounded pool of libpq connections. Every operation leases a connection, runs
/// its statement, and returns the connection to the pool, so the number of open connections stays
/// inside the configured bound instead of growing with the calls made.
class SqlJobStateStore final : public JobStateStore {
 public:
  /// @brief Opens the bounded pool and checks that the database answers.
  /// @param dsn PostgreSQL connection string for the generator's role.
  /// @param max_connections Pool size, in [1, 64].
  [[nodiscard]] static auto open(std::string_view dsn, std::size_t max_connections)
      -> Result<SqlJobStateStore>;
  SqlJobStateStore(const SqlJobStateStore&) = delete;
  auto operator=(const SqlJobStateStore&) -> SqlJobStateStore& = delete;
  SqlJobStateStore(SqlJobStateStore&&) noexcept = default;
  auto operator=(SqlJobStateStore&&) noexcept -> SqlJobStateStore& = default;

  [[nodiscard]] auto cancel_job(std::int64_t job_id) -> Result<bool> override;
  [[nodiscard]] auto fail_job(std::int64_t job_id) -> Result<bool> override;
  [[nodiscard]] auto release_job(std::int64_t job_id, std::string_view worker) -> Result<bool> override;
  [[nodiscard]] auto job_task(std::int64_t job_id) -> Result<std::optional<JobTaskIdentity>> override;
  [[nodiscard]] auto job_state(std::int64_t job_id) -> Result<std::optional<std::string>> override;
  [[nodiscard]] auto org_llm_calls(std::string_view organization_id) -> Result<std::size_t> override;

  /// @brief The bounded pool this store owns, for health and capacity inspection.
  [[nodiscard]] auto pool() const noexcept -> const cms::db::PgPool&;
  [[nodiscard]] auto pool() noexcept -> cms::db::PgPool& { return *pool_; }

 private:
  explicit SqlJobStateStore(std::shared_ptr<cms::db::PgPool> pool);
  std::shared_ptr<cms::db::PgPool> pool_;
};

/// @brief Runtime limits the daemon enforces around each forked generation child.
struct DaemonLimits {
  std::vector<std::string> worker_arguments;
  std::string worker_name{};
  std::chrono::milliseconds cancel_grace{DEFAULT_CANCEL_GRACE};
  std::chrono::milliseconds poll_interval{50};
  std::chrono::milliseconds heartbeat_interval{120000};
  std::chrono::milliseconds cancel_check_interval{250};
  std::chrono::milliseconds cancel_retry_delay{50};
  std::size_t cancel_persist_attempts{3};
  QuotaPolicy quota{};
  /// Called after both subscriptions are established, so the ready marker follows real readiness.
  std::function<Result<void>()> on_ready{};
  /// Optional OTLP exporter that receives one span and RED sample per finished job.
  cms::obs::OtlpHttpExporter* exporter{nullptr};
};

/// @brief The JetStream daemon: one fresh fork/exec child per job, broadcast cancel, and quota caps.
class GeneratorDaemon {
 public:
  GeneratorDaemon(GeneratorTransport& transport, BankClient& bank, JobStateStore& state,
                  DaemonLimits limits);
  ~GeneratorDaemon();
  GeneratorDaemon(const GeneratorDaemon&) = delete;
  auto operator=(const GeneratorDaemon&) -> GeneratorDaemon& = delete;

  /// @brief Runs until both subscriptions end or stop() is called, then reaps every child.
  [[nodiscard]] auto run() -> Result<void>;

  /// @brief Stops the loop and asks active children to terminate within the grace window.
  void stop();

 private:
  struct ActiveJob {
    std::int64_t job_id{0};
    std::string organization_id;
    std::atomic<bool> cancel_requested{false};
    std::atomic<pid_t> pid{-1};
  };

  auto cancel_loop() -> void;
  auto dispatch_job(WireMessage message) -> void;
  auto supervise(ChildProcess child, const std::shared_ptr<ActiveJob>& active,
                 const WireMessage& message, std::int64_t deadline_unix_ms) -> void;
  auto handle_cancel(const WireMessage& message, MessageStream& stream) -> void;
  auto dead_letter(const WireMessage& original, std::string_view stream_name,
                   std::string_view dlq_subject, std::string_view proto_type, std::string_view reason)
      -> Result<void>;
  auto finish_worker() -> void;
  auto record_error(std::string_view message) -> void;
  auto persist_cancel(std::int64_t job_id) -> bool;
  auto is_terminal(std::int64_t job_id) -> bool;
  auto settle_after_exit(std::int64_t job_id, std::string_view message) -> Result<bool>;
  void record_job_execution(const WireMessage& message, std::int64_t job_id,
                            std::chrono::system_clock::time_point started,
                            std::chrono::system_clock::time_point finished, bool ok);

  GeneratorTransport& transport_;
  BankClient& bank_;
  JobStateStore& state_;
  DaemonLimits limits_;
  QuotaLedger quota_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> failed_{false};
  mutable std::mutex error_mutex_;
  std::string error_message_;
  std::mutex active_mutex_;
  std::map<std::int64_t, std::shared_ptr<ActiveJob>> active_;
  std::set<std::int64_t> cancelled_jobs_;
  std::mutex worker_mutex_;
  std::condition_variable workers_done_;
  std::size_t live_workers_{0};
  std::unique_ptr<MessageStream> jobs_stream_;
  std::unique_ptr<MessageStream> cancels_stream_;
  std::thread cancel_thread_;
};

}  // namespace cms::generate
