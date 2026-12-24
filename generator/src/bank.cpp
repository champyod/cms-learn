#include <cms/generate/bank.hpp>

#include <utility>

namespace cms::generate {

void MemoryBankClient::add_task(TaskFacts facts) {
  tasks_[std::pair{std::string{facts.task_id}, facts.task_version}] = std::move(facts);
}

void MemoryBankClient::add_certification(CertificationRecord record) {
  recorded_.push_back(std::move(record));
}

auto MemoryBankClient::task_facts(std::string_view task_id, std::int32_t task_version)
    -> Result<TaskFacts> {
  const auto found = tasks_.find(std::pair{std::string{task_id}, task_version});
  if (found == tasks_.end()) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "task " + std::string{task_id} + " version " +
                                           std::to_string(task_version) + " does not exist"));
  }
  return found->second;
}

auto MemoryBankClient::latest_task(std::string_view task_id) -> Result<TaskFacts> {
  auto newest = std::optional<TaskFacts>{};
  for (const auto& [key, facts] : tasks_) {
    if (key.first != task_id) {
      continue;
    }
    if (!newest.has_value() || facts.task_version > newest->task_version) {
      newest = facts;
    }
  }
  if (!newest.has_value()) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "task " + std::string{task_id} + " is not in the record"));
  }
  return *newest;
}

auto MemoryBankClient::record_certification(const CertificationRecord& record)
    -> Result<CertificationReceipt> {
  if (record.task_id.empty() || record.task_version <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a certification names a task and a positive version"));
  }
  if (record.outcome != "verified" && record.outcome != "failed") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a certification outcome is verified or failed, not \"" +
                                           record.outcome + "\""));
  }
  auto stored = record;
  recorded_.push_back(std::move(stored));
  const auto id = "cert-" + std::to_string(next_id_++);
  return CertificationReceipt{.certification_id = id, .outcome = record.outcome};
}

auto MemoryBankClient::latest_certification(std::string_view task_id, std::int32_t task_version)
    -> Result<std::optional<StoredCertification>> {
  for (auto it = recorded_.rbegin(); it != recorded_.rend(); ++it) {
    if (it->task_id == task_id && it->task_version == task_version) {
      return std::optional<StoredCertification>{StoredCertification{
          .outcome = it->outcome,
          .commit_id = it->commit_id,
          .checks_json = it->checks_json,
          .evidence_json = it->evidence_json}};
    }
  }
  return std::optional<StoredCertification>{};
}

auto MemoryBankClient::certification_count(std::string_view task_id) const -> std::size_t {
  auto count = std::size_t{0};
  for (const auto& record : recorded_) {
    if (record.task_id == task_id) {
      ++count;
    }
  }
  return count;
}

auto MemoryBankClient::latest_record(std::string_view task_id) const -> const CertificationRecord* {
  for (auto it = recorded_.rbegin(); it != recorded_.rend(); ++it) {
    if (it->task_id == task_id) {
      return &*it;
    }
  }
  return nullptr;
}

}  // namespace cms::generate
