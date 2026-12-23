#include <cms/generate/budget.hpp>
#include <cms/generate/model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <sqlpp23/sqlpp23.h>
#include <unistd.h>

#include <cms/db/connection.hpp>

#include "live_database.hpp"

namespace {

SQLPP_CREATE_NAME_TAG(reserved_count);
using reserved_row = ::sqlpp::result_row_t<
    ::sqlpp::field_spec_t<reserved_count_t::_sqlpp_name_tag, ::sqlpp::integral>>;

class CountingClient final : public cms::generate::ModelClient {
 public:
  explicit CountingClient(int fail_before = 0) : fail_before_(fail_before) {}

  [[nodiscard]] auto reserve_call_index() -> cms::Result<std::int32_t> override {
    return next_index_++;
  }

  [[nodiscard]] auto complete(std::string_view, std::int32_t call_index)
      -> cms::Result<cms::generate::Completion> override {
    ++calls_;
    if (calls_ <= fail_before_) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "simulated call failure"));
    }
    return cms::generate::Completion{
        .text = "answer", .call = cms::generate::ModelCall{.model_id = "m",
                                                           .prompt_version = "v",
                                                           .seed = 1,
                                                           .call_index = call_index}};
  }

  [[nodiscard]] auto calls() const -> int { return calls_; }

 private:
  int fail_before_{0};
  int calls_{0};
  std::int32_t next_index_{0};
};

}  // namespace

TEST_CASE("every LLM attempt is charged before the call and the cap stops a mid-job call", "[budget]") {
  auto budget = std::make_shared<cms::generate::MemoryLlmBudget>(2);
  auto counting = std::make_unique<CountingClient>();
  auto* raw = counting.get();
  auto client = cms::generate::BudgetedModelClient{std::move(counting), budget};
  client.begin_job("org-a");

  REQUIRE(client.complete("one", 0).has_value());
  REQUIRE(client.complete("two", 1).has_value());
  const auto third = client.complete("three", 2);

  REQUIRE(!third.has_value());
  CHECK(third.error().code == cms::ErrorCode::conflict);
  CHECK(third.error().message.find("LLM budget") != std::string::npos);
  CHECK(raw->calls() == 2);
  CHECK(budget->used_for("org-a") == 2);
  CHECK(budget->used_for("org-b") == 0);
}

TEST_CASE("a retried model call charges each attempt and stops when the budget is spent", "[budget]") {
  auto budget = std::make_shared<cms::generate::MemoryLlmBudget>(2);
  auto counting = std::make_unique<CountingClient>(2);
  auto* raw = counting.get();
  auto client = cms::generate::BudgetedModelClient{std::move(counting), budget};
  client.begin_job("org-retry");

  const auto answered = cms::generate::ask_again(client, "prompt");

  REQUIRE(!answered.has_value());
  CHECK(answered.error().code == cms::ErrorCode::conflict);
  CHECK(raw->calls() == 2);
  CHECK(budget->used_for("org-retry") == 2);
}

TEST_CASE("a budgeted client refuses to call before the job organization is bound", "[budget]") {
  auto budget = std::make_shared<cms::generate::MemoryLlmBudget>(5);
  auto counting = std::make_unique<CountingClient>();
  auto* raw = counting.get();
  auto client = cms::generate::BudgetedModelClient{std::move(counting), budget};

  const auto refused = client.complete("prompt", 0);

  REQUIRE(!refused.has_value());
  CHECK(raw->calls() == 0);
}

TEST_CASE("a zero LLM budget cap is refused instead of being treated as unlimited", "[budget]") {
  auto budget = std::make_shared<cms::generate::MemoryLlmBudget>(0);
  auto counting = std::make_unique<CountingClient>();
  auto* raw = counting.get();
  auto client = cms::generate::BudgetedModelClient{std::move(counting), budget};
  client.begin_job("org-zero");

  const auto refused = client.complete("prompt", 0);

  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("positive") != std::string::npos);
  CHECK(raw->calls() == 0);
}

TEST_CASE("the durable per-org budget survives a new budget instance and rejects the over-cap call", "[budget][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  const std::string organization = "org-budget-live-" + std::to_string(::getpid());
  auto database = cms::generate::test::live_database();
  database.execute_text("DELETE FROM llm_budget_usage WHERE organization_id = $1", {organization});

  auto first = cms::generate::DurableLlmBudget{cms::generate::test::live_config(), 2};
  REQUIRE(first.charge(organization).has_value());
  REQUIRE(first.charge(organization).has_value());
  const auto over = first.charge(organization);
  REQUIRE(!over.has_value());
  CHECK(over.error().code == cms::ErrorCode::conflict);

  auto second = cms::generate::DurableLlmBudget{cms::generate::test::live_config(), 2};
  const auto after_restart = second.charge(organization);
  REQUIRE(!after_restart.has_value());
  CHECK(after_restart.error().code == cms::ErrorCode::conflict);

  auto rows = ::sqlpp::result_t<cms::db::result, reserved_row>{database.query_text(
      "SELECT reserved_calls::bigint AS reserved_count FROM llm_budget_usage "
      "WHERE organization_id = $1 AND budget_period = to_char(now() at time zone 'UTC', 'YYYY-MM')",
      {organization})};
  REQUIRE(!rows.empty());
  CHECK(rows.front().reserved_count == 2);
  database.execute_text("DELETE FROM llm_budget_usage WHERE organization_id = $1", {organization});
}
