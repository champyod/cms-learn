#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>

namespace cms::generate {

inline constexpr std::string_view JUDGE_JOBS_STREAM = "CMS_JUDGE_JOBS";
inline constexpr std::string_view JUDGE_PROBE_SUBJECT = "cms.judge.jobs.probe";
inline constexpr std::string_view JUDGE_JOB_PROTO_TYPE = "cms.v1.JudgeJob";
inline constexpr std::int32_t JUDGE_JOB_KIND_GENERATOR_PROBE = 3;

/// @brief One generator probe submitted to the judge over NATS JetStream.
struct JudgeProbeRequest {
  std::string job_id;
  std::string run_id;
  std::string task_id;
  std::int32_t task_version{0};
  std::string request_id;
  std::string traceparent;
};

/// @brief Port to the judge service, which accepts probes and certifications only over NATS CMS_JUDGE_JOBS.
class JudgeClient {
 public:
  virtual ~JudgeClient() = default;

  /// @brief Publishes one `cms.v1.JudgeJob` probe to `cms.judge.jobs.probe`.
  [[nodiscard]] virtual auto submit_generator_probe(const JudgeProbeRequest& request) -> Result<void> = 0;
};

/// @brief NATS-backed judge client using the deployment's publisher and mandatory wire headers.
class NatsJudgeClient final : public JudgeClient {
 public:
  explicit NatsJudgeClient(cms::bus::BusPublisher& publisher);

  [[nodiscard]] auto submit_generator_probe(const JudgeProbeRequest& request) -> Result<void> override;

 private:
  cms::bus::BusPublisher& publisher_;
};

}  // namespace cms::generate
