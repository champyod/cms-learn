#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>
#include <cms/judge/worker.hpp>

namespace cms::judge::runtime {

/// @brief Shared scratch-volume directories used by `judge-broker` and `judge-runner`.
struct HandoffLayout {
  std::filesystem::path root;
  std::filesystem::path staging;
  std::filesystem::path inbox;
  std::filesystem::path processing;
  std::filesystem::path outbox;
};

/// @brief Disposition written by `judge-runner` after finishing a claimed handoff job.
enum class HandoffStatus : std::uint8_t { ack, nak, fail };

/// @brief Completed runner result read back by `judge-broker`.
struct HandoffOutcome {
  HandoffStatus status{HandoffStatus::fail};
  std::int64_t retry_delay_ms{0};
  std::string message;
  std::vector<nsjail::PublishedEvent> events;
};

/// @brief Creates the `staging`, `inbox`, `processing`, and `outbox` handoff directories.
/// @param handoff_dir Absolute handoff root on the shared scratch volume.
/// @return Validated directory layout or an error.
[[nodiscard]] auto ensure_handoff_directories(const std::filesystem::path& handoff_dir)
    -> Result<HandoffLayout>;

/// @brief Encodes one PublishedEvent (subject, binary payload, and all headers) into one line.
/// @param event Event to serialize.
/// @return Single newline-free line suitable for `.events` handoff files.
[[nodiscard]] auto encode_handoff_event(const nsjail::PublishedEvent& event) -> std::string;

/// @brief Decodes one line produced by `encode_handoff_event`.
/// @param line Serialized event line.
/// @return Decoded event or `invalid_argument`.
[[nodiscard]] auto decode_handoff_event(std::string_view line) -> Result<nsjail::PublishedEvent>;

/// @brief Stages a verified job bundle atomically from `staging/<job_id>` into `inbox/<job_id>`.
/// @param layout Shared handoff layout.
/// @param message Original stream delivery (subject, payload, delivery count).
/// @param job Decoded job matching `message.payload`.
/// @param source_bytes Verified source bytes.
/// @param task_archive_bytes Verified task archive bytes (empty when `task_archive_ref.key` is empty).
/// @return Success or an error.
[[nodiscard]] auto stage_handoff_job(const HandoffLayout& layout,
                                     const nsjail::StreamMessage& message,
                                     const wire::JudgeJob& job, std::string_view source_bytes,
                                     std::string_view task_archive_bytes) -> Result<void>;

/// @brief Atomically claims the next pending job by renaming `inbox/<id>` to `processing/<id>`.
/// @param layout Shared handoff layout.
/// @return Claimed `job_id`, or `std::nullopt` when `inbox` is empty.
[[nodiscard]] auto claim_next_handoff_job(const HandoffLayout& layout)
    -> Result<std::optional<std::string>>;

/// @brief Executes one claimed job in `judge-runner` without network, NATS, or S3 access.
/// @param layout Shared handoff layout.
/// @param job_id Claimed job directory name under `processing/`.
/// @param config Worker configuration (manifest, deploy_dir, scratch_root, retry policy).
/// @param executor Sandbox executor.
/// @return Worker run summary after `.events` and `.done` have been atomically published.
[[nodiscard]] auto process_claimed_handoff_job(const HandoffLayout& layout,
                                               std::string_view job_id,
                                               const nsjail::WorkerConfig& config,
                                               nsjail::SandboxExecutor& executor)
    -> Result<nsjail::WorkerRunSummary>;

/// @brief Reads `.events` and `.done` for a staged job once `judge-runner` finishes.
/// @param layout Shared handoff layout.
/// @param job_id Job identifier.
/// @return Completed outcome, or `std::nullopt` while the job is still running.
[[nodiscard]] auto poll_handoff_result(const HandoffLayout& layout, std::string_view job_id)
    -> Result<std::optional<HandoffOutcome>>;

/// @brief Removes all handoff files and directories belonging to `job_id`.
/// @param layout Shared handoff layout.
/// @param job_id Job identifier.
void cleanup_handoff_job(const HandoffLayout& layout, std::string_view job_id);

/// @brief Runs one pulled job through the broker side: S3 verify, stage, heartbeat wait, publish, ack/nak.
/// @param layout Shared handoff layout.
/// @param message Pulled JetStream job delivery.
/// @param stream Stream used for `+WPI`, `+ACK`, and delayed `-NAK`.
/// @param bundles Verified S3 bundle reader.
/// @param publisher Event publisher for `CMS_JUDGE_EVENTS`.
/// @param ack_wait_ns JetStream ack wait in nanoseconds.
/// @param max_deliver Maximum delivery attempts before terminal `system_failed`.
/// @param retry_delay_ms Base retry delay in milliseconds for `ErrorCode::unavailable`.
/// @param poll_interval_ms Sleep interval while waiting for `outbox/<job_id>.done`.
/// @param stop_requested Stop predicate checked while waiting (in-flight work still completes).
/// @return Worker run summary describing whether the job was acknowledged, retried, or failed.
[[nodiscard]] auto run_broker_job(const HandoffLayout& layout,
                                  const nsjail::StreamMessage& message,
                                  nsjail::MessageStream& stream, nsjail::BundleReader& bundles,
                                  nsjail::EventPublisher& publisher, std::int64_t ack_wait_ns,
                                  std::int32_t max_deliver, std::int64_t retry_delay_ms,
                                  std::int64_t poll_interval_ms = 25,
                                  const std::function<bool()>& stop_requested = {})
    -> Result<nsjail::WorkerRunSummary>;

}  // namespace cms::judge::runtime
