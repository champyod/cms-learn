#include <cms/generate/planner.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/generate/data_frame.hpp>

#include "json.hpp"
#include "text.hpp"

namespace cms::generate {
namespace {

constexpr std::string_view ANSWER_SHAPE =
    "Answer with one JSON object and nothing else. Your reply begins with { and ends with }; it carries no code "
    "fence, no heading, no sentence before or after it, and no commentary inside it.\n"
    "Every value must be valid JSON on its own: a count or a bound written as a plain number (write 1000000, never "
    "10^6), and an expression or a range written as a string (write \"1 <= n <= 2000\", never the same characters "
    "unquoted). A value that is not valid JSON fails the whole plan.\n"
    "The object carries:\n"
    "  \"approach\": the specific idea this plan uses, named by what it maintains or how it moves (for example a "
    "running prefix total, or halving the interval), never a bare topic label;\n"
    "  \"intended_complexity\": exactly one of O(1), O(log n), O(n), O(n log n), O(n log^2 n), O(n^2), "
    "O(n^2 log n), O(n^3), O(n sqrt n) or O(2^n), written exactly as listed and with nothing else in the field, "
    "because the limit this task gets is derived from that one form;\n"
    "  \"fits_bounds\": true when that cost fits the declared constraints, false when it cannot.\n"
    "  \"fits_bounds\" is a JSON boolean — true or false, never a string, never 1 or 0.\n"
    "  \"trap\": one sentence naming what a reader is meant to believe about the task — the plausible but wrong "
    "first idea the statement will tempt them with — because step 4 writes the statement from that sentence alone.\n"
    "Spell the four names exactly as they appear above: approach, intended_complexity, fits_bounds, trap. A "
    "misspelled name is a missing field and the whole answer is refused.\n"
    "Every other key of the object is the plan itself: the constraints, the subtasks and their intents, and one "
    "limits object. Two of them say what this candidate is, and step 1 reads them before any other step does.\n"
    "  \"technique_concept\": how the solution models this problem and moves over it, in one or two sentences "
    "— what it treats as objects (positions, ranges, intervals, a graph of neighbours) and what it computes over "
    "them. Not a textbook name on its own: write what the objects are and what happens to them.\n"
    "  \"setting\": one concrete world this task can live in, drawn from the theme you are given, in one "
    "sentence.\n"
    "  \"setting_names\": the five to eight words that world supplies (people, places, things, units), "
    "comma separated.\n"
    "  \"why_distinct\": one sentence naming how this concept differs from the other three candidates' concepts.\n"
    "  \"topics_used\": a JSON array of the topic ids from the brief that this plan actually uses — every topic "
    "the brief lists must appear.\n"
    "Two candidates whose concepts take the same objects are one plan written twice, however differently they "
    "are phrased, and the round is refused.\n"
    "  \"limits\": {\"time_ms\": <whole number>, \"memory_mb\": <whole number>} — exactly these two keys, each a "
    "whole number; a sentence, a float or an extra key where an object belongs fails the plan.\n"
    "Each subtask is a group that admits fewer cases than the task: it must name at least one bound narrower than "
    "the task's own — a smaller max_n, a larger min_n, a smaller value_max or a larger value_min. A bound equal to "
    "the task's own narrows nothing, so a group carrying only those admits every case and fails the plan before "
    "any group is scored. No two subtasks may admit the same set of cases.\n"
    "  With a task admitting n up to 2000, a group {\"position\": 3, \"max_n\": 2000} is refused because it names "
    "the task's own bound; {\"position\": 3, \"min_n\": 1001} stands, because it admits fewer cases.\n"
    "Subtask keys position, min_n, max_n, value_min and value_max are whole numbers: leave out a bound the group "
    "does not narrow instead of writing null or a string, and never write an expression in a numeric field.\n"
    "Each subtask's \"method_class\" names the cost class of the method that earns it, written exactly as one of "
    "O(1), O(log n), O(n), O(n log n), O(n log^2 n), O(n^2), O(n^2 log n), O(n^3), O(n sqrt n) or O(2^n): the group "
    "is worth what its method is worth, and the points are derived from that class, not chosen here.";

using detail::trimmed;

constexpr std::string_view ROLE =
    "You plan one competitive-programming task for a school judge. You do not write it.";

/// The theme each candidate places its task in, by shard. Naming the theme keeps the four settings different
/// worlds rather than one world written four ways; the candidate still chooses the concrete setting inside it.
constexpr std::array SETTING_THEME_BY_SHARD = {
    std::string_view{"planets and their orbits"},
    std::string_view{"a night food market"},
    std::string_view{"a hospital ward"},
    std::string_view{"a mountain railway"},
};

/// A model occasionally answers a well-formed request with text that is not the JSON object it was asked for.
/// Asking the identical question again is the recovery; repairing the text would be a guess about what it meant.
constexpr std::size_t MAX_ANSWERS_PER_CANDIDATE = 2;

/// @brief The brief's topics as one list, e.g. "prefix-sums, range-query".
auto topic_list(const std::vector<std::string>& topics) -> std::string {
  auto joined = std::string{};
  for (const auto& topic : topics) {
    if (!joined.empty()) {
      joined += ", ";
    }
    joined += topic;
  }
  return joined;
}

/// @brief The objects a candidate's concept takes: its stated concept, falling back to its approach.
auto concept_objects(const CandidatePlan& candidate) -> std::vector<std::string> {
  if (!candidate.technique_concept.empty()) {
    return detail::object_words(candidate.technique_concept);
  }
  return detail::object_words(candidate.approach);
}

/// @brief Whether two candidates' concepts take the same objects.
auto repeated_concept(const std::vector<CandidatePlan>& candidates) -> std::optional<std::string> {
  auto seen = std::vector<std::vector<std::string>>{};
  seen.reserve(candidates.size());
  for (const auto& candidate : candidates) {
    const auto objects = concept_objects(candidate);
    for (const auto& other : seen) {
      if (detail::same_objects(objects, other)) {
        return candidate.technique_concept.empty() ? candidate.approach : candidate.technique_concept;
      }
    }
    seen.push_back(objects);
  }
  return std::nullopt;
}

/// @return The brief topics @p candidate does not name in its `topics_used`, in the brief's order.
auto missing_topics(const CandidatePlan& candidate, const std::vector<std::string>& required) -> std::vector<std::string> {
  auto missing = std::vector<std::string>{};
  for (const auto& topic : required) {
    if (std::find(candidate.topics_used.begin(), candidate.topics_used.end(), topic) ==
        candidate.topics_used.end()) {
      missing.push_back(topic);
    }
  }
  return missing;
}

/// @brief Asks one shard as call @p call_index, and asks again with the refusal when the answer cannot be read
/// or does not use every topic the brief lists.
auto ask_shard(ModelClient& client, std::string_view prompt, std::int32_t call_index,
               const std::vector<std::string>& required_topics) -> Result<CandidatePlan> {
  // A malformed answer or a call that failed on the way is a fault of that attempt, not of the plan: the same
  // question is asked again, up to a bounded count, and the refusal is only reported once every ask failed.
  // Nothing is repaired or guessed here, so a plan this returns is always one the model actually answered.
  auto candidate = Result<CandidatePlan>{std::unexpected(Error::make(ErrorCode::unavailable, "no answer yet"))};
  auto asked = std::string{prompt};
  auto parsed_refusal = false;
  for (std::size_t attempt = 1; attempt <= MAX_ANSWERS_PER_CANDIDATE; ++attempt) {
    const auto completion = attempt == 1 ? ask_again(client, prompt, call_index) : ask_again(client, asked);
    if (!completion) {
      if (!parsed_refusal) {
        candidate = std::unexpected(completion.error());
      }
      continue;
    }
    candidate = parse_candidate(*completion);
    if (candidate) {
      const auto missing = missing_topics(*candidate, required_topics);
      if (missing.empty()) {
        break;
      }
      candidate = std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "candidate " + std::to_string(call_index + 1) + " names no use of the topic" +
              (missing.size() > 1 ? "s " : " ") + topic_list(missing) +
              "; every topic the brief lists must appear in topics_used"));
    }
    parsed_refusal = true;
    asked = detail::with_refusal(prompt, candidate.error().message);
  }
  return candidate;
}

}  // namespace

auto planner_prompt(const Brief& brief, std::size_t shard, std::size_t count) -> Result<std::string> {
  const auto data = frame_data(ModelData{.label = "the teacher's brief", .text = render_brief(brief)});
  if (!data) {
    return std::unexpected(data.error());
  }
  const auto topic_text = brief.topics.size() >= 2
                              ? "these topics: " + topic_list(brief.topics)
                              : "this topic: " + topic_list(brief.topics);
  const auto topics = frame_data(ModelData{.label = "the task's topics", .text = topic_text});
  if (!topics) {
    return std::unexpected(topics.error());
  }
  const auto index = (shard - 1) % SETTING_THEME_BY_SHARD.size();
  auto prompt = std::string{ROLE};
  prompt += "\n\n";
  prompt += *data;
  prompt += "\nThis is candidate " + std::to_string(shard) + " of " + std::to_string(count) + ". ";
  if (brief.topics.size() >= 2) {
    prompt += "The task teaches the topics in the block below as data. Build a plan that uses these topics "
              "together in one task — say how each topic is used and how "
              "they mix; do not replace them with a different technique. The candidates must be four different "
              "plans: differ in how they combine the topics. ";
  } else {
    prompt += "The task teaches the topic in the block below as data. Build a plan that uses this topic — say "
              "what it is used for; do not replace it with a different "
              "technique. The candidates must be four different plans: differ in how they use the topic. ";
  }
  prompt += "\n" + *topics + "\n";
  prompt += "Place the task in the theme \"" + std::string{SETTING_THEME_BY_SHARD[index]} + "\".\n\n";
  prompt += ANSWER_SHAPE;
  return prompt;
}

auto plan_candidates(ModelClient& client, const Brief& brief, std::size_t count)
    -> Result<std::vector<CandidatePlan>> {
  if (count < MINIMUM_CANDIDATES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "step 1 asks for at least " + std::to_string(MINIMUM_CANDIDATES) + " candidate plans and was asked for " +
            std::to_string(count)));
  }
  const auto complete = refuse_incomplete_brief(brief);
  if (!complete) {
    return std::unexpected(complete.error());
  }
  auto topics = std::vector<std::string>{};
  topics.reserve(brief.topics.size());
  for (const auto& topic : brief.topics) {
    topics.emplace_back(trimmed(topic));
  }

  auto prompts = std::vector<std::string>{};
  prompts.reserve(count);
  for (std::size_t shard = 1; shard <= count; ++shard) {
    const auto prompt = planner_prompt(brief, shard, count);
    if (!prompt) {
      return std::unexpected(prompt.error());
    }
    prompts.push_back(*prompt);
  }
  // Every index is reserved before any thread runs, so a retry from one shard can never take the index another
  // shard's first call was meant to carry.
  auto indices = std::vector<std::int32_t>{};
  indices.reserve(count);
  for (std::size_t shard = 0; shard < count; ++shard) {
    const auto index = client.reserve_call_index();
    if (!index) {
      return std::unexpected(index.error());
    }
    if (*index < 0 || *index >= MAX_CALLS_PER_JOB) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "the job would reserve call " + std::to_string(*index + 1) +
              ", above the per-job cap of " + std::to_string(MAX_CALLS_PER_JOB) + " model call(s)"));
    }
    indices.push_back(*index);
  }
  auto candidates = std::vector<CandidatePlan>{};
  candidates.reserve(count);
  for (auto base = std::size_t{0}; base < count; base += MAX_CONCURRENT_MODEL_CALLS) {
    auto answers = std::vector<std::future<Result<CandidatePlan>>>{};
    const auto end = std::min(count, base + MAX_CONCURRENT_MODEL_CALLS);
    answers.reserve(end - base);
    for (auto shard = base; shard < end; ++shard) {
      answers.push_back(std::async(std::launch::async, [&client, &topics, asked = prompts[shard],
                                                         index = indices[shard]] {
        return ask_shard(client, asked, index, topics);
      }));
    }
    for (auto& answer : answers) {
      auto candidate = answer.get();
      if (!candidate) {
        return std::unexpected(candidate.error());
      }
      candidates.push_back(std::move(*candidate));
    }
  }

  const auto repeated = repeated_concept(candidates);
  if (repeated) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "two of the " + std::to_string(count) + " candidates take the same objects (\"" + *repeated +
            "\"); four candidates are four plans, and a plan written twice is not a second opinion"));
  }
  return candidates;
}

}  // namespace cms::generate
