#include <cms/generate/budget.hpp>

#include <exception>
#include <string>
#include <utility>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>

namespace cms::generate {
namespace {

SQLPP_CREATE_NAME_TAG(budget_calls);
using budget_row = ::sqlpp::result_row_t<
    ::sqlpp::field_spec_t<budget_calls_t::_sqlpp_name_tag, ::sqlpp::integral>>;

constexpr std::string_view RESERVE_SQL = R"(
INSERT INTO llm_budget_usage (organization_id, budget_period, reserved_calls)
VALUES ($1, to_char(now() at time zone 'UTC', 'YYYY-MM'), 1)
ON CONFLICT (organization_id, budget_period) DO UPDATE
SET reserved_calls = llm_budget_usage.reserved_calls + 1, updated_at = now()
WHERE llm_budget_usage.reserved_calls < $2
RETURNING reserved_calls AS budget_calls
)";

}  // namespace

DurableLlmBudget::DurableLlmBudget(std::shared_ptr<const cms::db::connection_config> config,
                                   std::uint64_t max_calls_per_org)
    : config_(std::move(config)), max_calls_per_org_(max_calls_per_org) {}

auto DurableLlmBudget::charge(std::string_view organization_id) -> Result<void> {
  if (organization_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "an LLM budget charge needs the job's organization"));
  }
  if (max_calls_per_org_ == 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "the per-organization LLM budget cap must be positive; zero is never unlimited"));
  }
  try {
    auto database = cms::db::connection{config_};
    auto rows = ::sqlpp::result_t<cms::db::result, budget_row>{database.query_text(
        std::string{RESERVE_SQL},
        {std::string{organization_id}, static_cast<std::int64_t>(max_calls_per_org_)})};
    if (rows.empty()) {
      return std::unexpected(Error::make(
          ErrorCode::conflict,
          "organization " + std::string{organization_id} + " reached its LLM budget of " +
              std::to_string(max_calls_per_org_) + " call(s) this month; the job stops here"));
    }
    return {};
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

MemoryLlmBudget::MemoryLlmBudget(std::uint64_t max_calls_per_org)
    : max_calls_per_org_(max_calls_per_org) {}

auto MemoryLlmBudget::charge(std::string_view organization_id) -> Result<void> {
  if (organization_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "an LLM budget charge needs the job's organization"));
  }
  if (max_calls_per_org_ == 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "the per-organization LLM budget cap must be positive; zero is never unlimited"));
  }
  const auto lock = std::scoped_lock{mutex_};
  const auto org = std::string{organization_id};
  for (auto& [key, count] : used_) {
    if (key == org) {
      if (count >= max_calls_per_org_) {
        return std::unexpected(Error::make(ErrorCode::conflict,
                                           "organization " + org + " reached its LLM budget of " +
                                               std::to_string(max_calls_per_org_) + " call(s)"));
      }
      ++count;
      return {};
    }
  }
  used_.emplace_back(org, 1);
  return {};
}

auto MemoryLlmBudget::used_for(std::string_view organization_id) const -> std::uint64_t {
  const auto lock = std::scoped_lock{mutex_};
  for (const auto& [key, count] : used_) {
    if (key == organization_id) {
      return count;
    }
  }
  return 0;
}

BudgetedModelClient::BudgetedModelClient(std::unique_ptr<ModelClient> inner,
                                         std::shared_ptr<LlmBudget> budget)
    : inner_(std::move(inner)), budget_(std::move(budget)) {}

void BudgetedModelClient::begin_job(std::string_view organization_id) {
  organization_ = std::string{organization_id};
  if (inner_ != nullptr) {
    inner_->begin_job(organization_id);
  }
}

auto BudgetedModelClient::reserve_call_index() -> Result<std::int32_t> {
  if (inner_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "no model client is configured"));
  }
  return inner_->reserve_call_index();
}

auto BudgetedModelClient::complete(std::string_view prompt, std::int32_t call_index)
    -> Result<Completion> {
  if (inner_ == nullptr || budget_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "no model client is configured"));
  }
  if (const auto charged = budget_->charge(organization_); !charged) {
    return std::unexpected(charged.error());
  }
  return inner_->complete(prompt, call_index);
}

}  // namespace cms::generate
