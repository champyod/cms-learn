#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/job_plan.hpp>
#include <cms/judge/nsjail_sandbox.hpp>
#include <cms/judge/polyglot.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {

inline constexpr std::string_view WORKER_BUNDLE_INPUT_FILE = "input.txt";
inline constexpr std::string_view WORKER_BUNDLE_ANSWER_FILE = "answer.txt";
inline constexpr std::string_view WORKER_BUNDLE_CHECKER_FILE = "checker";
inline constexpr std::string_view WORKER_BUNDLE_INTERACTOR_FILE = "interactor";
inline constexpr std::string_view WORKER_BUNDLE_GRADER_FILE = "grader.cpp";
inline constexpr std::string_view WORKER_BUNDLE_SCORE_FILE = "score.txt";
inline constexpr std::int64_t DEFAULT_SUBTASK_MAX_SCORE = 100;
inline constexpr std::size_t MAX_SOURCE_BUNDLE_BYTES = 1024U * 1024U;
inline constexpr std::size_t MAX_CHECKER_CAPTURE_BYTES = 256U * 1024U;
inline constexpr std::int64_t WALL_CLOCK_GRACE_MS = 1000;
inline constexpr std::int32_t DEFAULT_MAX_DELIVER = 3;
inline constexpr std::int64_t DEFAULT_RETRY_DELAY_MS = 2'000;
inline constexpr std::int64_t MAX_RETRY_DELAY_MS = 30'000;

/// @brief One raw job message pulled from `CMS_JUDGE_JOBS`.
struct StreamMessage {
  std::string subject;
  std::vector<std::byte> payload;
  std::string ack_token;
  std::int32_t delivery_count{1};
};

/// @brief Abstract JetStream pull/ack surface used by the worker.
class MessageStream {
 public:
  virtual ~MessageStream() = default;

  /// @brief Returns the next message, or nothing when no job is pending.
  [[nodiscard]] virtual auto next_message() -> Result<std::optional<StreamMessage>> = 0;

  /// @brief Acknowledges a completed message.
  [[nodiscard]] virtual auto acknowledge(std::string_view ack_token) -> Result<void> = 0;

  /// @brief Extends the JetStream ack lease with an InProgress heartbeat.
  [[nodiscard]] virtual auto extend_progress(std::string_view ack_token) -> Result<void> = 0;

  /// @brief Negative-acknowledges a message for delayed JetStream redelivery.
  /// @param ack_token Delivery reply token.
  /// @param delay_ms Backoff delay in milliseconds (0 sends immediate `-NAK`).
  [[nodiscard]] virtual auto negative_acknowledge(std::string_view ack_token,
                                                  std::int64_t delay_ms) -> Result<void> = 0;
};

/// @brief One event ready to publish on `CMS_JUDGE_EVENTS`.
struct PublishedEvent {
  std::string subject;
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::byte> payload;
};

/// @brief Abstract event publish sink.
class EventPublisher {
 public:
  virtual ~EventPublisher() = default;
  [[nodiscard]] virtual auto publish(const PublishedEvent& event) -> Result<void> = 0;
};

/// @brief Abstract SHA-256-verified bundle reader (the worker verifies the digest again).
class BundleReader {
 public:
  virtual ~BundleReader() = default;
  [[nodiscard]] virtual auto read_bundle(const wire::ObjectRef& ref) -> Result<std::string> = 0;
};

/// @brief Outcome of one sandbox execution phase.
struct ProcessOutcome {
  int exit_code{-1};
  bool timed_out{false};
  bool oom_killed{false};
  bool output_limit_exceeded{false};
  std::string stdout_text;
  std::string stderr_text;
  std::string cgroup_events_summary;
  std::int32_t time_ms{0};
  std::int32_t memory_kb{0};
};

/// @brief Abstract sandbox executor with a heartbeat tick callback for long waits.
class SandboxExecutor {
 public:
  using Tick = std::function<Result<void>()>;
  virtual ~SandboxExecutor() = default;
  [[nodiscard]] virtual auto execute(const SandboxSpec& spec, const Tick& tick)
      -> Result<ProcessOutcome> = 0;
};

/// @brief Concrete executor that writes the rendered nsjail config, runs the pinned absolute
/// nsjail binary inside a fresh cgroup v2 child, ticks heartbeats while waiting, and reads
/// cpu.stat/memory.peak/memory.events before removing the cgroup.
struct NsjailExecutorConfig {
  std::string nsjail_path;
  std::string cgroup_root;
  std::string config_directory;
  std::uint32_t cgroup_cpu_percent{100};
  std::uint32_t outside_uid{DEFAULT_SANDBOX_OUTSIDE_UID};
  std::uint32_t outside_gid{DEFAULT_SANDBOX_OUTSIDE_GID};
};

class NsjailExecutor : public SandboxExecutor {
 public:
  [[nodiscard]] static auto create(NsjailExecutorConfig config) -> Result<NsjailExecutor>;

  [[nodiscard]] auto execute(const SandboxSpec& spec, const Tick& tick)
      -> Result<ProcessOutcome> override;

 private:
  explicit NsjailExecutor(NsjailExecutorConfig config) noexcept;

  NsjailExecutorConfig config_;
};

/// @brief Validates the worker scratch/deploy configuration.
struct WorkerConfig {
  std::int64_t ack_wait_ns{180'000'000'000};
  std::string scratch_root;
  std::string deploy_dir;
  PolyglotManifest manifest;
  std::int32_t max_deliver{DEFAULT_MAX_DELIVER};
  std::int64_t retry_delay_ms{DEFAULT_RETRY_DELAY_MS};
  std::uint32_t outside_uid{DEFAULT_SANDBOX_OUTSIDE_UID};
  std::uint32_t outside_gid{DEFAULT_SANDBOX_OUTSIDE_GID};
};

/// @brief Summary of one processed job.
struct WorkerRunSummary {
  std::string job_id;
  bool system_failed{false};
  std::size_t events_published{0};
  bool acknowledged{false};
  bool retried{false};
  std::int64_t retry_delay_ms{0};
};

/// @brief Stateless judge worker lifecycle over injected stream, bundle, sandbox, and event seams.
class JudgeWorker {
 public:
  /// @param config Validated worker configuration and manifest.
  /// @param stream Job stream.
  /// @param bundles SHA-256-verified bundle reader.
  /// @param executor Sandbox executor.
  /// @param publisher Event publisher.
  JudgeWorker(WorkerConfig config, MessageStream& stream, BundleReader& bundles,
              SandboxExecutor& executor, EventPublisher& publisher);

  /// @brief Pulls and processes one job; returns nothing when the stream is empty.
  [[nodiscard]] auto poll_once() -> Result<std::optional<WorkerRunSummary>>;

  /// @brief Processes one already-pulled message through the full lifecycle.
  [[nodiscard]] auto process_message(const StreamMessage& message) -> Result<WorkerRunSummary>;

 private:
  WorkerConfig config_;
  MessageStream* stream_;
  BundleReader* bundles_;
  SandboxExecutor* executor_;
  EventPublisher* publisher_;
};

/// @brief Validates and loads the worker configuration from deploy and scratch directories.
/// @param scratch_root Absolute scratch root.
/// @param deploy_dir Absolute deploy/nsjail directory.
/// @param ack_wait_ns JetStream ack wait in nanoseconds.
[[nodiscard]] auto load_worker_config(const std::string& scratch_root, const std::string& deploy_dir,
                                      std::int64_t ack_wait_ns) -> Result<WorkerConfig>;

/// @brief Makes the scratch root traversable by the mapped sandbox uid (0755; job dirs stay 0750).
/// @param scratch_root Absolute scratch root directory.
/// @return Success or `invalid_argument`/`unavailable` error.
[[nodiscard]] auto ensure_scratch_root_access(const std::string& scratch_root) -> Result<void>;

/// @brief Builds the `CMS_JUDGE_EVENTS` headers and publishes one capped JudgeEvent.
/// @param publisher Event sink.
/// @param job Subject job.
/// @param event Event fields; caps are applied before encoding.
/// @return Success or the publish failure.
[[nodiscard]] auto publish_judge_event(EventPublisher& publisher, const wire::JudgeJob& job,
                                       wire::JudgeEvent event) -> Result<void>;

}  // namespace cms::judge::nsjail
