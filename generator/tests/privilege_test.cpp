#include <cms/generate/artefact.hpp>
#include <cms/generate/budget.hpp>
#include <cms/generate/candidates.hpp>
#include <cms/generate/job_request.hpp>
#include <cms/generate/solution.hpp>
#include <cms/generate/specification.hpp>
#include <cms/generate/test_plan.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <drogon/orm/DbClient.h>
#include <unistd.h>

#include <cms/db/connection.hpp>
#include <cms/generate/sampler.hpp>

#include "memory_store.hpp"

namespace {

constexpr char APP_DSN_VARIABLE[] = "CMSLEAN_APP_TEST_DSN";

auto app_dsn() -> const char* { return std::getenv(APP_DSN_VARIABLE); }

auto app_config() -> std::shared_ptr<const cms::db::connection_config> {
  static const auto* owner = new std::shared_ptr<::drogon::orm::DbClient>(
      ::drogon::orm::DbClient::newPgClient(std::string{app_dsn()}, 2));
  return std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = *owner});
}

auto call(std::int32_t index) -> cms::generate::ModelCall {
  return cms::generate::ModelCall{.model_id = "privilege-model",
                                  .prompt_version = "v1",
                                  .seed = 1,
                                  .call_index = index};
}

}  // namespace

TEST_CASE("the least-privilege cms_generator_app role writes every evidence table without UPDATE",
          "[privilege][live]") {
  if (app_dsn() == nullptr) {
    SKIP("CMSLEAN_APP_TEST_DSN is not set");
  }
  auto database = cms::db::connection{app_config()};
  const auto task_id = "privilege-app-" + std::to_string(::getpid());
  const auto job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = task_id,
                                                    .task_version = 1,
                                                    .brief = "brief",
                                                    .description = "description"});
  REQUIRE(job.has_value());
  auto store = cms::generate::test::MemoryStore{};
  const auto config = app_config();
  auto& client = *config->client;

  auto artefacts = cms::generate::SqlArtefactSink{client, store};
  REQUIRE(artefacts
              .record(*job, {cms::generate::Artefact{.step = 1,
                                                     .kind = "probe",
                                                     .locale = {},
                                                     .home = cms::generate::ArtefactHome::row,
                                                     .object_key = {},
                                                     .bytes = "probe",
                                                     .call = call(0)}})
              .has_value());

  auto candidates = cms::generate::SqlCandidateSink{client};
  auto plan = cms::generate::CandidatePlan{.approach = "prefix sums",
                                           .intended_complexity = "O(n log n)",
                                           .fits_bounds = true,
                                           .technique_concept = "positions as objects",
                                           .setting = "a market",
                                           .setting_names = "stall, price",
                                           .why_distinct = "its objects differ",
                                           .topics_used = {"prefix-sums"},
                                           .plan_json = "{\"approach\":\"prefix sums\"}",
                                           .call = call(0)};
  auto judgement = cms::generate::Judgement{
      .records = {cms::generate::CandidateRecord{.position = 1,
                                                 .plan = plan,
                                                 .chosen = true,
                                                 .reason = "the only plan"}},
      .answer = "{\"chosen\":1}",
      .call = call(1)};
  REQUIRE(candidates.record(*job, judgement).has_value());

  auto specifications = cms::generate::SqlSpecificationSink{client, store};
  const auto bounds = cms::TaskBounds{.min_n = 1, .max_n = 2, .value_min = 0, .value_max = 1};
  const auto smallest = cms::generate::smallest_case(bounds);
  REQUIRE(smallest.has_value());
  auto answer = cms::generate::Step3Answer{
      .specification = cms::generate::Specification{.input = "n then n values",
                                                    .output = "their sum",
                                                    .bounds = bounds,
                                                    .subtasks = {}},
      .limit = cms::generate::DerivedLimit{.time_limit_ms = 1000,
                                           .memory_used_limit_mb = 256,
                                           .memory_reserved_limit_mb = 512,
                                           .derivation = "derived for the role proof"},
      .oracle_source = "int main() { return 0; }",
      .answer_json = "{\"input\":\"n then n values\"}",
      .call = call(2)};
  const auto oracle = cms::generate::OracleCheck{.smallest_input = smallest->input, .answer = "0"};
  REQUIRE(specifications.record(*job, answer, oracle).has_value());

  auto solutions = cms::generate::SqlSolutionSink{client, store};
  const auto solution = cms::generate::Step5Answer{
      .reference = cms::generate::WrittenSolution{.position = 0,
                                                  .source = "int main() { return 0; }",
                                                  .call = call(3)},
      .partials = {},
      .reference_answer = "int main() { return 0; }"};
  REQUIRE(solutions.record(*job, solution, {}).has_value());

  auto plans = cms::generate::SqlTestPlanSink{client, store};
  auto program = [](std::string_view role, std::int32_t index) {
    return cms::generate::TestProgram{.role = std::string{role},
                                      .source = "int main() { return 0; }",
                                      .call = call(index)};
  };
  auto test_plan = cms::generate::Step6Answer{
      .generator = program("generator", 4),
      .checker = program("checker", 5),
      .validator = program("validator", 6),
      .cases = {cms::generate::GeneratedCase{.subtask_position = 1,
                                             .seed = 1,
                                             .n = 1,
                                             .input = "1\n0\n",
                                             .expected = "0\n"}}};
  REQUIRE(plans.record(*job, test_plan, {}).has_value());

  auto refusal = std::string{};
  try {
    database.execute_text("UPDATE generation_artefacts SET digest = digest WHERE job_id = $1", {*job});
  } catch (const std::exception& error) {
    refusal = error.what();
  }
  CHECK(refusal.find("permission denied") != std::string::npos);
}

TEST_CASE("the app role charges the durable per-org LLM budget through its table grant", "[privilege][live]") {
  if (app_dsn() == nullptr) {
    SKIP("CMSLEAN_APP_TEST_DSN is not set");
  }
  const auto organization = "privilege-org-" + std::to_string(::getpid());
  auto budget = cms::generate::DurableLlmBudget{app_config(), 1};
  REQUIRE(budget.charge(organization).has_value());
  const auto over = budget.charge(organization);
  REQUIRE(!over.has_value());
  CHECK(over.error().code == cms::ErrorCode::conflict);
}
