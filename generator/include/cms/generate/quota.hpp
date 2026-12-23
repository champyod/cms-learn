#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace cms::generate {

/// @brief Per-daemon caps on concurrent jobs and the durable per-org LLM call cap the daemon checks first.
/// Every cap must be positive; zero is refused rather than read as unlimited.
struct QuotaPolicy {
  std::size_t max_concurrent_jobs{0};
  std::size_t max_concurrent_jobs_per_org{0};
  std::size_t max_llm_calls_per_org{0};
};

enum class AdmissionStatus : std::uint8_t { admitted, concurrency_limit };

/// @brief The outcome of one admission check.
struct Admission {
  AdmissionStatus status{AdmissionStatus::admitted};
  std::string reason;
};

/// @brief Counts active jobs per organization; budget use is durable in cms_generator.llm_budget_usage.
class QuotaLedger {
 public:
  explicit QuotaLedger(QuotaPolicy policy);

  [[nodiscard]] auto try_admit(std::string_view organization_id) -> Admission;
  void release(std::string_view organization_id);

  [[nodiscard]] auto active_total() const -> std::size_t;
  [[nodiscard]] auto active_for(std::string_view organization_id) const -> std::size_t;
  [[nodiscard]] auto policy() const -> const QuotaPolicy& { return policy_; }

 private:
  mutable std::mutex mutex_;
  QuotaPolicy policy_;
  std::size_t active_total_{0};
  std::map<std::string, std::size_t> active_by_org_;
};

}  // namespace cms::generate
