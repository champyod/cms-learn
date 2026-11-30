#include <cms/generate/planner.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/generate/data_frame.hpp>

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
    "  \"approach\": the algorithmic family this plan is built on, in a few words;\n"
    "  \"intended_complexity\": exactly one of O(1), O(log n), O(n), O(n log n), O(n log^2 n), O(n^2), "
    "O(n^2 log n), O(n^3), O(n sqrt n) or O(2^n), written exactly as listed and with nothing else in the field, "
    "because the limit this task gets is derived from that one form;\n"
    "  \"fits_bounds\": true when that cost fits the declared constraints, false when it cannot.\n"
    "  \"trap\": one sentence naming what a reader is meant to believe about the task — the plausible but wrong "
    "first idea the statement will tempt them with — because step 4 writes the statement from that sentence alone.\n"
    "Every other key of the object is the plan itself: the constraints, the subtasks and their intents, the "
    "limits you would derive, and the technique. Later steps read those keys, so name a fact you would defend.\n"
    "Each subtask is a group that admits fewer cases than the task: it must narrow at least one bound — a smaller "
    "max_n, a larger min_n, a smaller value_max or a larger value_min — because a subtask that admits every case "
    "the task admits is the whole task and is refused, and no two subtasks may admit the same set of cases.\n"
    "Subtask keys position, min_n, max_n, value_min and value_max are whole numbers: leave out a bound the group "
    "does not narrow instead of writing null or a string, and never write an expression in a numeric field.\n"
    "Each subtask's \"method_class\" names the cost class of the method that earns it, written exactly as one of "
    "O(1), O(log n), O(n), O(n log n), O(n log^2 n), O(n^2), O(n^2 log n), O(n^3), O(n sqrt n) or O(2^n): the group "
    "is worth what its method is worth, and the points are derived from that class, not chosen here.";

constexpr std::string_view ROLE =
    "You plan one competitive-programming task for a school judge. You do not write it.";

/// The four paradigm families a candidate is drawn from, by shard. A model cannot see the other candidates, so
/// "write something different" converges: naming the family each candidate must use is what makes four answers
/// four plans, and these four cover the shapes a school task is solved with rather than any one task's idea.
constexpr std::array PARADIGM_BY_SHARD = {
    std::string_view{"the most direct approach: try every candidate answer and pick the best one"},
    std::string_view{"a cumulative or prefix technique: keep a running total, minimum or count as you scan once"},
    std::string_view{"divide and conquer: split the input, solve each half, and combine the two answers"},
    std::string_view{"dynamic programming over a position: at each index keep the best value that ends there"},
};

/// A model occasionally answers a well-formed request with text that is not the JSON object it was asked for.
/// Asking the identical question again is the recovery; repairing the text would be a guess about what it meant.
constexpr std::size_t MAX_ANSWERS_PER_CANDIDATE = 2;

auto repeated_approach(const std::vector<CandidatePlan>& candidates) -> std::optional<std::string> {
  auto seen = std::vector<std::string>{};
  seen.reserve(candidates.size());
  for (const auto& candidate : candidates) {
    const auto folded = detail::normalised(candidate.approach);
    for (const auto& other : seen) {
      if (other == folded) {
        return candidate.approach;
      }
    }
    seen.push_back(folded);
  }
  return std::nullopt;
}

}  // namespace

auto planner_prompt(const Brief& brief, std::size_t shard, std::size_t count) -> Result<std::string> {
  const auto data = frame_data(ModelData{.label = "the teacher's brief", .text = render_brief(brief)});
  if (!data) {
    return std::unexpected(data.error());
  }
  auto prompt = std::string{ROLE};
  prompt += "\n\n";
  prompt += *data;
  prompt += "\nThis is candidate " + std::to_string(shard) + " of " + std::to_string(count) +
            ". Build this plan on " + std::string{PARADIGM_BY_SHARD[(shard - 1) % PARADIGM_BY_SHARD.size()]} +
            ". The candidates must be four different families, so do not reach for another candidate's family "
            "even when it is the better one for this task.\n\n";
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

  auto candidates = std::vector<CandidatePlan>{};
  candidates.reserve(count);
  for (std::size_t shard = 1; shard <= count; ++shard) {
    const auto prompt = planner_prompt(brief, shard, count);
    if (!prompt) {
      return std::unexpected(prompt.error());
    }
    // A malformed answer or a call that failed on the way is a fault of that attempt, not of the plan: the same
    // question is asked again, up to a bounded count, and the refusal is only reported once every ask failed.
    // Nothing is repaired or guessed here, so a plan this returns is always one the model actually answered.
    auto candidate = Result<CandidatePlan>{std::unexpected(Error::make(ErrorCode::unavailable, "no answer yet"))};
    auto asked = std::string{*prompt};
    for (std::size_t attempt = 1; attempt <= MAX_ANSWERS_PER_CANDIDATE; ++attempt) {
      const auto completion = ask_again(client, asked);
      if (!completion) {
        candidate = std::unexpected(completion.error());
        continue;
      }
      candidate = parse_candidate(*completion);
      if (candidate) {
        break;
      }
      asked = cms::generate::detail::with_refusal(*prompt, candidate.error().message);
    }
    if (!candidate) {
      return std::unexpected(candidate.error());
    }
    candidates.push_back(std::move(*candidate));
  }

  const auto repeated = repeated_approach(candidates);
  if (repeated) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "two of the " + std::to_string(count) + " candidates name the same approach (\"" + *repeated +
            "\"); four candidates are four plans, and a plan written twice is not a second opinion"));
  }
  return candidates;
}

}  // namespace cms::generate
