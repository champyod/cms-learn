#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/generate/model.hpp>

namespace cms::generate {

/// @brief Charges one LLM attempt against an organization's budget before the call is sent.
class LlmBudget {
 public:
  virtual ~LlmBudget() = default;
  [[nodiscard]] virtual auto charge(std::string_view organization_id) -> Result<void> = 0;
};

/// @brief Durable budget backed by cms_generator.llm_budget_usage: an atomic upsert per attempt.
class DurableLlmBudget final : public LlmBudget {
 public:
  DurableLlmBudget(std::shared_ptr<const cms::db::connection_config> config,
                   std::uint64_t max_calls_per_org);
  [[nodiscard]] auto charge(std::string_view organization_id) -> Result<void> override;

 private:
  std::shared_ptr<const cms::db::connection_config> config_;
  std::uint64_t max_calls_per_org_{0};
};

/// @brief In-memory budget for unit tests, with the same per-attempt charge contract.
class MemoryLlmBudget final : public LlmBudget {
 public:
  explicit MemoryLlmBudget(std::uint64_t max_calls_per_org);
  [[nodiscard]] auto charge(std::string_view organization_id) -> Result<void> override;
  [[nodiscard]] auto used_for(std::string_view organization_id) const -> std::uint64_t;

 private:
  mutable std::mutex mutex_;
  std::uint64_t max_calls_per_org_{0};
  std::vector<std::pair<std::string, std::uint64_t>> used_;
};

/// @brief Wraps a model client so every attempt is charged to the job's organization before it is sent.
class BudgetedModelClient final : public ModelClient {
 public:
  BudgetedModelClient(std::unique_ptr<ModelClient> inner, std::shared_ptr<LlmBudget> budget);

  void begin_job(std::string_view organization_id) override;
  [[nodiscard]] auto reserve_call_index() -> Result<std::int32_t> override;
  [[nodiscard]] auto complete(std::string_view prompt, std::int32_t call_index)
      -> Result<Completion> override;

 private:
  std::unique_ptr<ModelClient> inner_;
  std::shared_ptr<LlmBudget> budget_;
  std::string organization_;
};

}  // namespace cms::generate
