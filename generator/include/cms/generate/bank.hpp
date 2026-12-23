#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief The task facts the generator reads from the Bank service boundary.
struct TaskFacts {
  std::string task_id{};
  std::int32_t task_version{0};
  std::int32_t difficulty{0};
  std::vector<std::string> topics{};
  std::string score_mode{};
  std::vector<std::string> languages{};
  std::vector<std::string> locales{};
  std::int64_t time_limit_ms{0};
  std::int64_t memory_used_limit_mb{0};
  std::int64_t memory_reserved_limit_mb{0};
  std::string content_hash{};
  std::string solution{};
  std::vector<std::int32_t> subtasks{};
  std::string organization_id{};
};

/// @brief One certification step 7 asks BankService::RecordCertification to record.
struct CertificationRecord {
  std::string idempotency_key;
  std::string task_id;
  std::int32_t task_version{0};
  std::string outcome;
  std::string commit_id;
  std::string checks_json;
  std::string evidence_json;
  std::string judge_run_id;
};

/// @brief What BankService::RecordCertification returned.
struct CertificationReceipt {
  std::string certification_id;
  std::string outcome;
};

/// @brief A certification already recorded for a task version, read back for revalidation.
struct StoredCertification {
  std::string outcome;
  std::string commit_id;
  std::string checks_json;
  std::string evidence_json;
};

/// @brief Port to BankService: task facts and certification records, with zero access to cms_bank.
class BankClient {
 public:
  virtual ~BankClient() = default;

  /// @return The task version's facts, or a refusal when the task version does not exist.
  [[nodiscard]] virtual auto task_facts(std::string_view task_id, std::int32_t task_version)
      -> Result<TaskFacts> = 0;

  /// @return The newest version's facts for @p task_id, or a refusal when the task has no version.
  [[nodiscard]] virtual auto latest_task(std::string_view task_id) -> Result<TaskFacts> = 0;

  /// @brief Records a certification outcome through BankService::RecordCertification.
  [[nodiscard]] virtual auto record_certification(const CertificationRecord& record)
      -> Result<CertificationReceipt> = 0;

  /// @return The newest certification for the task version, or nothing when none exists.
  [[nodiscard]] virtual auto latest_certification(std::string_view task_id, std::int32_t task_version)
      -> Result<std::optional<StoredCertification>> = 0;
};

/// @brief In-memory Bank boundary used by tests and local wiring.
class MemoryBankClient final : public BankClient {
 public:
  void add_task(TaskFacts facts);
  void add_certification(CertificationRecord record);

  [[nodiscard]] auto task_facts(std::string_view task_id, std::int32_t task_version)
      -> Result<TaskFacts> override;
  [[nodiscard]] auto latest_task(std::string_view task_id) -> Result<TaskFacts> override;
  [[nodiscard]] auto record_certification(const CertificationRecord& record)
      -> Result<CertificationReceipt> override;
  [[nodiscard]] auto latest_certification(std::string_view task_id, std::int32_t task_version)
      -> Result<std::optional<StoredCertification>> override;

  [[nodiscard]] auto certifications() const -> const std::vector<CertificationRecord>& {
    return recorded_;
  }
  [[nodiscard]] auto certification_count(std::string_view task_id) const -> std::size_t;
  [[nodiscard]] auto latest_record(std::string_view task_id) const -> const CertificationRecord*;
  void clear_certifications() { recorded_.clear(); }

 private:
  std::map<std::pair<std::string, std::int32_t>, TaskFacts> tasks_;
  std::vector<CertificationRecord> recorded_;
  std::int64_t next_id_{1};
};

}  // namespace cms::generate
