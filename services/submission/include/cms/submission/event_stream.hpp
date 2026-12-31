#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <cms/authz/policy.hpp>
#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::submission {

/// @brief One Server-Sent Event frame mapped from a judge event.
struct SseFrame {
  std::string event;
  std::string id;
  std::string data;
};

/// @brief Maps a judge event kind to its SSE event name.
/// @param kind Event kind.
/// @return `compiling`, `compiled`, `test`, `subtask`, `run`, `system_failed`, or empty when unspecified.
[[nodiscard]] auto sse_event_name(cms::judge::wire::JudgeEventKind kind) noexcept -> std::string_view;

/// @brief Encodes a judge event as an SSE frame with capped text fields.
/// @param event Event to map.
/// @return Frame with event name, `<job_id>:<event_seq>` id, and JSON data.
[[nodiscard]] auto judge_event_to_sse_frame(const cms::judge::wire::JudgeEvent& event) -> SseFrame;

/// @brief Resolves the owning principal of a submission for actor-scoped fan-out.
class SubmissionOwnerResolver {
 public:
  virtual ~SubmissionOwnerResolver() = default;

  /// @brief Returns the principal UUID text that owns @p submission_id.
  /// @param submission_id Submission UUID text.
  /// @return Owner principal UUID text or an error.
  [[nodiscard]] virtual auto owner_of(std::string_view submission_id) const -> Result<std::string> = 0;
};

/// @brief Supplies the effective `expose_full_test_diagnostics` toggle for a submission.
class DiagnosticsVisibility {
 public:
  virtual ~DiagnosticsVisibility() = default;

  /// @brief Reports whether checker diagnostics may be shown for @p submission_id.
  /// @param submission_id Submission UUID text.
  /// @return Toggle or an error; callers mask diagnostics when the lookup fails.
  [[nodiscard]] virtual auto expose_full_test_diagnostics(std::string_view submission_id) const
      -> Result<bool> = 0;
};

/// @brief Visibility source that always exposes full diagnostics (used by tests and trusted sinks).
class AlwaysExposedDiagnostics : public DiagnosticsVisibility {
 public:
  [[nodiscard]] auto expose_full_test_diagnostics(std::string_view submission_id) const
      -> Result<bool> override {
    (void)submission_id;
    return true;
  }
};

/// @brief In-process actor-scoped fan-out of judge events to SSE subscribers keyed by job id.
class SseBroker {
 public:
  using Listener = std::function<void(const SseFrame&)>;

  /// @param owners Owner resolver used to scope learner subscriptions and delivery.
  explicit SseBroker(SubmissionOwnerResolver& owners) noexcept;

  /// @brief Registers a listener for every event of one job.
  /// @param actor Authenticated subscriber; requires `submission:read`.
  /// @param job_id Validated single-token job identifier.
  /// @param submission_id Submission the stream belongs to.
  /// @param listener Callback invoked synchronously for each matching frame.
  /// @return Subscription id or `permission_denied` when a learner does not own the submission.
  [[nodiscard]] auto subscribe(const cms::authz::ActorContext& actor, std::string job_id,
                               std::string submission_id, Listener listener)
      -> Result<std::uint64_t>;

  /// @brief Removes a subscription.
  /// @param subscription_id Id returned by subscribe().
  void unsubscribe(std::uint64_t subscription_id);

  /// @brief Publishes a judge event to every authorized subscriber of its job id.
  /// @param event Judge event with a validated job id.
  /// @return Number of listeners that completed without throwing, or `invalid_argument`.
  [[nodiscard]] auto publish(const cms::judge::wire::JudgeEvent& event) -> Result<std::size_t>;

  /// @brief Publishes a prebuilt frame to authorized subscribers of @p job_id.
  /// @param job_id Job identifier.
  /// @param submission_id Submission that owns the stream.
  /// @param frame SSE frame.
  /// @return Number of listeners that completed without throwing.
  auto publish_frame(const std::string& job_id, const std::string& submission_id,
                     const SseFrame& frame) -> std::size_t;

  /// @brief Returns the number of active subscriptions.
  /// @return Subscription count.
  [[nodiscard]] auto subscription_count() const -> std::size_t;

  /// @brief Returns the total number of frames delivered across all subscriptions.
  /// @return Delivered frame count.
  [[nodiscard]] auto delivered_frames() const -> std::uint64_t;

  /// @brief Returns the number of listener invocations that threw (isolated and skipped).
  /// @return Listener failure count.
  [[nodiscard]] auto listener_failures() const -> std::uint64_t;

 private:
  struct Subscription {
    std::string job_id;
    std::string submission_id;
    bool privileged{false};
    std::string principal_id;
    Listener listener;
  };

  mutable std::mutex mutex_;
  SubmissionOwnerResolver* owners_;
  std::map<std::uint64_t, Subscription> subscriptions_;
  std::uint64_t next_subscription_{1};
  std::uint64_t delivered_frames_{0};
  std::uint64_t listener_failures_{0};
};

/// @brief Result of ingesting one NATS judge-event message.
struct IngestOutcome {
  bool ignored{false};
  SseFrame frame;
  std::size_t delivered{0};
  cms::judge::wire::JudgeEvent event;
};

/// @brief Validates a NATS event subject/payload and actor, masks hidden diagnostics, and fans out.
class EventIngest {
 public:
  /// @param broker Actor-scoped fan-out broker.
  /// @param diagnostics Diagnostics visibility source.
  EventIngest(SseBroker& broker, DiagnosticsVisibility& diagnostics) noexcept;

  /// @brief Ingests one raw `cms.v1.JudgeEvent` message.
  /// @param actor Consumer identity; requires `submission:read` and a service or admin kind.
  /// @param subject NATS subject `cms.judge.events.<job_kind>.<job_id>`.
  /// @param payload Raw protobuf bytes.
  /// @return Frame and delivery count, an ignored outcome for non-submission kinds or stale
  ///         sequences, or `invalid_argument`/`permission_denied`.
  [[nodiscard]] auto ingest(const cms::authz::ActorContext& actor, std::string_view subject,
                            std::span<const std::byte> payload) -> Result<IngestOutcome>;

 private:
  SseBroker* broker_;
  DiagnosticsVisibility* diagnostics_;
  std::map<std::string, std::int64_t> last_sequence_;
  std::map<std::pair<std::string, std::int32_t>, bool> failing_message_emitted_;
};

}  // namespace cms::submission
