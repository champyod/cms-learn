#include <cms/generate/grpc_mapping.hpp>

#include <string>

namespace cms::generate {

auto task_facts_from_detail(const cms::v1::TaskDetail& detail) -> Result<TaskFacts> {
  if (!detail.has_summary()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "bank returned a task without its summary"));
  }
  const auto& summary = detail.summary();
  auto facts = TaskFacts{};
  facts.task_id = summary.ref().task_id();
  facts.task_version = summary.ref().task_version();
  if (facts.task_id.empty() || facts.task_version <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "bank returned a task without its version identity"));
  }
  facts.difficulty = summary.difficulty();
  for (const auto& topic : summary.topic_ids()) {
    facts.topics.push_back(topic);
  }
  for (const auto& token : detail.language_tokens()) {
    facts.languages.push_back(token);
  }
  facts.time_limit_ms = detail.time_limit_ms();
  facts.memory_used_limit_mb = detail.memory_used_limit_mb();
  facts.memory_reserved_limit_mb = detail.memory_reserved_limit_mb();
  facts.content_hash = detail.content_hash_sha256();
  for (const auto& subtask : detail.subtasks()) {
    facts.subtasks.push_back(subtask.position());
  }
  // TaskDetail declares no organization_id, score_mode, reference solution or content locale list.
  return facts;
}

auto active_snapshot_from_proto(const cms::v1::GetActiveSnapshotResponse& response)
    -> ActiveSnapshot {
  auto snapshot = ActiveSnapshot{};
  snapshot.active_version = response.active_version();
  snapshot.snapshot_digest_sha256 = response.snapshot_digest_sha256();
  for (const auto& setting : response.settings()) {
    snapshot.settings.push_back(SettingValue{
        .key = setting.key(),
        .value_json = setting.value_json(),
        .tier = static_cast<std::int32_t>(setting.tier()),
        .hot_reloadable = setting.hot_reloadable(),
    });
  }
  return snapshot;
}

auto certification_outcome_to_proto(std::string_view outcome)
    -> Result<cms::v1::CertificationOutcome> {
  if (outcome == "verified") {
    return cms::v1::CERTIFICATION_OUTCOME_VERIFIED;
  }
  if (outcome == "failed") {
    return cms::v1::CERTIFICATION_OUTCOME_FAILED;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                     "a certification outcome is verified or failed, not \"" +
                                         std::string{outcome} + "\""));
}

auto certification_outcome_name(cms::v1::CertificationOutcome outcome) -> std::string_view {
  if (outcome == cms::v1::CERTIFICATION_OUTCOME_VERIFIED) {
    return "verified";
  }
  if (outcome == cms::v1::CERTIFICATION_OUTCOME_FAILED) {
    return "failed";
  }
  if (outcome == cms::v1::CERTIFICATION_OUTCOME_PENDING) {
    return "pending";
  }
  return {};
}

auto bank_caller_caps() -> std::vector<std::string> {
  return {"content:read", "content:write", "generation:write"};
}

}  // namespace cms::generate
