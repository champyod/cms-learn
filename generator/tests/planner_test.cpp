// Step 1 asks for four independent candidate plans and refuses anything that is not four distinct ones.

#include <cms/generate/brief.hpp>
#include <cms/generate/model.hpp>
#include <cms/generate/planner.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr auto MODEL_ID = "deployer-model";
constexpr auto PROMPT_VERSION = "planner-v1";
constexpr std::int64_t SEED = 20261029;

auto brief() -> cms::generate::Brief {
  auto value = cms::generate::Brief{};
  value.difficulty = "1800";
  value.topics = {"prefix-sums", "range-query"};
  value.locales = {"en", "th"};
  value.io = "n and q, then the sequence, then q pairs";
  value.brief = "one query over a sequence";
  return value;
}

auto answer(std::string_view approach, bool fits = true,
            std::string_view concept_text = "positions are objects and a running total is computed over them",
            std::string_view topics = "[\"prefix-sums\", \"range-query\"]") -> std::string {
  return "{\"approach\": \"" + std::string{approach} +
         "\", \"intended_complexity\": \"O(n log n)\", \"fits_bounds\": " + (fits ? "true" : "false") +
         ", \"technique_concept\": \"" + std::string{concept_text} +
         "\", \"setting\": \"a market stall\", \"setting_names\": \"stall, price, scale\", "
         "\"why_distinct\": \"it treats positions as objects\", \"topics_used\": " + std::string{topics} +
         ", \"constraints\": {\"n\": 200000}}";
}

auto four_answers() -> std::vector<std::string> {
  return {answer("prefix sums", true, "positions are objects and a running total is computed over them"),
          answer("segment tree", true, "nodes of a binary tree are objects and intervals are combined over nodes"),
          answer("sqrt decomposition", true, "blocks of positions are objects and each block keeps its own total"),
          answer("mo's algorithm", true, "queries are objects and their endpoints move over the sequence")};
}

auto planner_for(std::vector<std::string> answers) -> cms::generate::RecordedClient {
  return cms::generate::RecordedClient{MODEL_ID, PROMPT_VERSION, SEED, std::move(answers)};
}

}  // namespace

TEST_CASE("four candidates come from four independent calls", "[generate]") {
  auto client = planner_for(four_answers());

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(planned.has_value());
  CHECK(planned->size() == cms::generate::MINIMUM_CANDIDATES);
  CHECK(client.prompts().size() == cms::generate::MINIMUM_CANDIDATES);
  CHECK((*planned)[0].approach == "prefix sums");
  CHECK((*planned)[3].approach == "mo's algorithm");
}

TEST_CASE("each candidate carries the call that produced it", "[generate]") {
  auto client = planner_for(four_answers());

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(planned.has_value());
  for (std::size_t index = 0; index < planned->size(); ++index) {
    CHECK((*planned)[index].call.model_id == MODEL_ID);
    CHECK((*planned)[index].call.prompt_version == PROMPT_VERSION);
    CHECK((*planned)[index].call.seed == SEED);
    CHECK((*planned)[index].call.call_index == static_cast<std::int32_t>(index));
  }
}

TEST_CASE("the plan body is kept as one minified JSON object", "[generate]") {
  auto answers = four_answers();
  // One of the ten forms the limit step derives from: a form outside that list is refused at the parse.
  answers[0] = "{\"approach\": \"prefix sums\", \"intended_complexity\": \"O(n log n)\", "
               "\"fits_bounds\": true, \"technique_concept\": \"positions are objects and a running total is computed "
               "over them\", "
               "\"setting\": \"a market stall\", \"setting_names\": \"stall, price\", "
               "\"why_distinct\": \"positions as objects\", "
               "\"topics_used\": [\"prefix-sums\", \"range-query\"]}";
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(planned.has_value());
  CHECK((*planned)[0].plan_json.find('\n') == std::string::npos);
  CHECK((*planned)[0].plan_json.find("\"approach\":\"prefix sums\"") != std::string::npos);
  CHECK((*planned)[0].intended_complexity == "O(n log n)");
}

TEST_CASE("a row the teacher left blank is marked as unset, not as a template's", "[generate]") {
  auto value = brief();
  value.constraints = "";
  value.cast = "";

  const auto prompt = cms::generate::planner_prompt(value, 1, 4);

  REQUIRE(prompt.has_value());
  // The brief used to print "(the template's)", which named a source that does not exist anywhere in this
  // repository: a reader of the prompt was told a template supplied the row, and no template ever did.
  CHECK(prompt->find("(the template's)") == std::string::npos);
  CHECK(prompt->find("constraints: (not set)") != std::string::npos);
  CHECK(prompt->find("cast: (not set)") != std::string::npos);
  // A row the teacher did set is still carried verbatim.
  CHECK(prompt->find("io: n and q, then the sequence, then q pairs") != std::string::npos);
}

TEST_CASE("each shard is told which candidate it is and what the teacher set", "[generate]") {
  const auto prompt = cms::generate::planner_prompt(brief(), 2, 4);

  REQUIRE(prompt.has_value());
  CHECK(prompt->find("candidate 2 of 4") != std::string::npos);
  CHECK(prompt->find("topics: prefix-sums") != std::string::npos);
  CHECK(prompt->find("difficulty: 1800") != std::string::npos);
  CHECK(prompt->find("fits_bounds") != std::string::npos);
}

TEST_CASE("each shard is told which topics to mix and that the four candidates differ in the mix",
          "[generate]") {
  const auto two = cms::generate::planner_prompt(brief(), 1, 4);

  REQUIRE(two.has_value());
  CHECK(two->find("these topics: prefix-sums, range-query") != std::string::npos);
  CHECK(two->find("uses these topics together in one task") != std::string::npos);
  CHECK(two->find("how they mix") != std::string::npos);
  CHECK(two->find("four different families") == std::string::npos);

  auto single = brief();
  single.topics = {"prefix-sums"};
  const auto one = cms::generate::planner_prompt(single, 1, 4);

  REQUIRE(one.has_value());
  CHECK(one->find("this topic: prefix-sums") != std::string::npos);
  CHECK(one->find("this topic") != std::string::npos);
}

TEST_CASE("a run below the floor of four is refused before a call", "[generate]") {
  auto client = planner_for(four_answers());

  const auto planned = cms::generate::plan_candidates(client, brief(), 3);

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("at least 4") != std::string::npos);
  CHECK(client.prompts().empty());
}

TEST_CASE("a brief without the rows the form requires is refused before a call", "[generate]") {
  auto client = planner_for(four_answers());
  auto incomplete = brief();
  incomplete.difficulty = "  ";

  const auto planned = cms::generate::plan_candidates(client, incomplete);

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("difficulty") != std::string::npos);
  CHECK(planned.error().message.find("topics") == std::string::npos);
  CHECK(client.prompts().empty());
}

TEST_CASE("four candidates whose concepts take the same objects are refused as one plan written four times",
          "[generate]") {
  auto answers = four_answers();
  answers[2] = answer("prefix sums again", true,
                      "cumulative prices at each stall keep positions as objects and running totals over them");
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("take the same objects") != std::string::npos);
}

TEST_CASE("a malformed answer is asked again instead of ending the step", "[generate]") {
  auto answers = four_answers();
  answers.push_back(answer("fenwick tree", true,
                           "cells of a binary indexed tree are objects and each keeps a partial total"));
  answers[1] = "{\"approach\": \"\", \"fits_bounds\": true}";
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  // Four candidates come from five calls: the malformed second answer is asked again, and the next recorded answer
  // takes its place. The step never refuses a plan it could still obtain by asking.
  REQUIRE(planned.has_value());
  CHECK(client.prompts().size() == 5);
}

TEST_CASE("the retry carries the reason the previous answer was refused", "[generate]") {
  auto answers = four_answers();
  answers.push_back(answer("fenwick tree", true,
                           "cells of a binary indexed tree are objects and each keeps a partial total"));
  answers[1] = "{\"approach\": \"\", \"fits_bounds\": true}";
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(planned.has_value());
  REQUIRE(client.prompts().size() == 5);
  // The second ask for shard 2 restates the contract plus what broke. Re-sending the identical prompt would be a
  // second guess that cannot know what the first one got wrong. The four shards reserve calls 0 to 3 before any
  // of them runs, so the retry carries the next call, 4.
  CHECK(client.prompts()[0].find("Your previous answer was refused") == std::string::npos);
  CHECK(client.prompts()[4].find("Your previous answer was refused") != std::string::npos);
  CHECK(client.prompts()[4].find("missing or has wrong") != std::string::npos);
}

TEST_CASE("an answer that stays prose names the call it arrived in", "[generate]") {
  auto answers = std::vector<std::string>(8, "Here is a plan: use a segment tree.");
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("the planner's answer for call ") != std::string::npos);
  CHECK(planned.error().message.find("not valid JSON") != std::string::npos);
}

TEST_CASE("a candidate that omits a brief topic is asked again naming the missing topic", "[generate]") {
  auto answers = four_answers();
  answers.push_back(answer("fenwick tree", true,
                           "cells of a binary indexed tree are objects and each keeps a partial total"));
  answers[1] = answer("segment tree", true,
                      "nodes of a binary tree are objects and intervals are combined over nodes",
                      "[\"prefix-sums\"]");
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(planned.has_value());
  REQUIRE(client.prompts().size() == 5);
  CHECK(client.prompts()[1].find("Your previous answer was refused") == std::string::npos);
  CHECK(client.prompts()[4].find("Your previous answer was refused") != std::string::npos);
  CHECK(client.prompts()[4].find("range-query") != std::string::npos);
  CHECK((*planned)[1].topics_used == std::vector<std::string>{"prefix-sums", "range-query"});
}

TEST_CASE("an answer without topics_used is refused at the parse", "[generate]") {
  auto answers = four_answers();
  answers[0] =
      "{\"approach\": \"prefix sums\", \"intended_complexity\": \"O(n log n)\", \"fits_bounds\": true, "
      "\"technique_concept\": \"positions are objects and a running total is computed over them\", "
      "\"setting\": \"a market stall\", \"setting_names\": \"stall, price\", "
      "\"why_distinct\": \"positions as objects\"}";
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("topics_used") != std::string::npos);
  CHECK(planned.error().message.find("missing or has wrong") != std::string::npos);
}

TEST_CASE("an answer whose topics_used is not a JSON array of strings is refused at the parse", "[generate]") {
  auto answers = four_answers();
  answers[0] = answer("prefix sums", true,
                      "positions are objects and a running total is computed over them", "\"prefix-sums\"");
  auto client = planner_for(answers);

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("topics_used") != std::string::npos);
}

TEST_CASE("a recording that runs out ends the step on the call that was not recorded", "[generate]") {
  auto client = planner_for({answer("prefix sums"), answer("segment tree"), answer("sqrt decomposition")});

  const auto planned = cms::generate::plan_candidates(client, brief());

  REQUIRE(!planned.has_value());
  CHECK(planned.error().message.find("recording holds 3") != std::string::npos);
}
