#pragma once

#include <cstdint>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>
#include <cms/submission/s3_source_store.hpp>
#include <cms/submission/submission_store.hpp>

namespace cms::submission {

inline constexpr std::string_view SUBMISSION_DOMAIN_DURABLE = "domain-event-submission";
inline constexpr std::string_view SUBMISSION_CONFIG_WATCHER_PREFIX =
    "service-config-watcher-submission-";
inline constexpr std::string_view JUDGE_EVENTS_DURABLE = "judge-events-submission";
inline constexpr std::string_view JUDGE_EVENTS_DLQ_SUBJECT = "cms.dlq.judge.events";
inline constexpr std::string_view DOMAIN_EVENTS_DLQ_SUBJECT = "cms.dlq.domain.events";
inline constexpr std::string_view CONTROL_EVENTS_DLQ_SUBJECT = "cms.dlq.control.events";

/// @brief Service identity used by submission's outbox/event consumers.
[[nodiscard]] auto submission_event_actor() -> cms::authz::ActorContext;

/// @brief Encodes `cms.v1.SubmissionSourceDeleteEvent` bytes for the transactional outbox.
[[nodiscard]] auto encode_submission_source_delete_event(
    std::string_view submission_id, std::string_view principal_id,
    const cms::judge::wire::ObjectRef& ref, std::string_view request_id)
    -> Result<std::vector<std::byte>>;

/// @brief Options for the durable `domain-event-submission` consumer on CMS_DOMAIN_EVENTS.
[[nodiscard]] auto submission_domain_consumer_options()
    -> cms::bus::PullConsumerOptions;

/// @brief Options for the durable `judge-events-submission` consumer on CMS_JUDGE_EVENTS.
[[nodiscard]] auto submission_judge_event_consumer_options()
    -> cms::bus::PullConsumerOptions;

/// @brief Options for the per-instance `service-config-watcher-submission-<instance>` consumer.
[[nodiscard]] auto submission_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions;

/// @brief Handles account_closed erasure and source_delete Garage deletion for submission.
[[nodiscard]] auto handle_submission_domain_event(SubmissionStore& store,
                                                  S3SourceObjectStore& source_store,
                                                  const cms::authz::ActorContext& actor,
                                                  const cms::bus::NatsMessage& message)
    -> Result<void>;

/// @brief Live configuration state updated by cms.control.snapshot.updated events.
struct SubmissionLiveConfig {
  mutable std::mutex mutex;
  std::int64_t active_version{0};
  std::string snapshot_digest;
  std::vector<std::string> changed_keys;

  [[nodiscard]] auto version() const -> std::int64_t;
};

/// @brief Applies cms.control.snapshot.updated / cms.control.cache.invalidate messages.
[[nodiscard]] auto handle_submission_control_event(SubmissionLiveConfig& config,
                                                   const cms::bus::NatsMessage& message)
    -> Result<void>;

}  // namespace cms::submission
