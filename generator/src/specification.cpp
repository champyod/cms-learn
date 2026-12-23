#include <cms/generate/specification.hpp>

#include "text.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include <simdjson.h>

#include "json.hpp"

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/transaction.hpp>
#include <cms/generate/data_frame.hpp>
#include <cms/object_store.hpp>

namespace cms::generate {
namespace {

using simdjson::dom::element;
using simdjson::dom::object;

constexpr std::string_view ARRAY_OF_INTEGERS = "n_then_values";
constexpr std::string_view SPECIFICATION_KIND = "specification";
constexpr std::string_view ORACLE_KIND = "oracle";
constexpr std::int16_t PROOF_STEP = 3;
constexpr std::int64_t BYTES_PER_VALUE = 8;
constexpr std::int64_t BYTES_PER_MB = 1024 * 1024;
/// One malformed answer is asked again with the refusal it earned; a second refusal is reported as it stands.
constexpr std::size_t MAX_ANSWERS_PER_SPECIFICATION = 2;

/// The one score mode that lets a task carry groups, as the field's own choices name it.
constexpr std::string_view SUBTASK_SCORE_MODE = "subtasks";
/// @return @p names as one list, so a refusal can name every missing fact in one message.
auto joined(const std::vector<std::string>& names) -> std::string {
  auto text = std::string{};
  for (std::size_t index = 0; index < names.size(); ++index) {
    text += index == 0 ? "" : ", ";
    text += names[index];
  }
  return text;
}

auto refuse(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

}  // namespace

auto read_bounds(const simdjson::dom::object& object, cms::TaskBounds& bounds) -> Result<void> {
  auto values = simdjson::dom::object{};
  if (object.at_key("bounds").get_object().get(values) != simdjson::SUCCESS) {
    return std::unexpected(refuse("the specification answer has no bounds object"));
  }
  const auto min_n = detail::field_integer(values, "min_n");
  const auto max_n = detail::field_integer(values, "max_n");
  const auto value_min = detail::field_integer(values, "value_min");
  const auto value_max = detail::field_integer(values, "value_max");
  auto missing = std::vector<std::string>{};
  if (!min_n) {
    missing.emplace_back("min_n");
  }
  if (!max_n) {
    missing.emplace_back("max_n");
  }
  if (!value_min) {
    missing.emplace_back("value_min");
  }
  if (!value_max) {
    missing.emplace_back("value_max");
  }
  if (!missing.empty()) {
    return std::unexpected(refuse("the specification's bounds are missing " + joined(missing)));
  }
  if (*min_n > *max_n) {
    return std::unexpected(refuse("the specification's bounds are inverted: min_n " +
                                  std::to_string(*min_n) + " is above max_n " + std::to_string(*max_n)));
  }
  if (*value_min > *value_max) {
    return std::unexpected(refuse("the specification's bounds are inverted: value_min " +
                                  std::to_string(*value_min) + " is above value_max " +
                                  std::to_string(*value_max)));
  }
  bounds = cms::TaskBounds{.min_n = *min_n, .max_n = *max_n, .value_min = *value_min, .value_max = *value_max};
  return {};
}

/// @return The bound @p name holds, nothing when it is absent, or a refusal when it holds another type: a bound a
/// reader cannot read is never silently the task's value.
auto bound_member(const simdjson::dom::object& subtask, std::string_view name)
    -> Result<std::optional<std::int64_t>> {
  auto element = simdjson::dom::element{};
  if (subtask.at_key(name).get(element) != simdjson::SUCCESS) {
    return std::optional<std::int64_t>{};
  }
  auto value = std::int64_t{0};
  if (element.get_int64().get(value) != simdjson::SUCCESS) {
    return std::unexpected(refuse("a subtask's " + std::string{name} + " is not an integer"));
  }
  return std::optional<std::int64_t>{value};
}

auto read_subtasks(const simdjson::dom::object& object, std::vector<SubtaskConstraint>& into)
    -> Result<void> {
  auto entries = simdjson::dom::array{};
  if (object.at_key("subtasks").get_array().get(entries) != simdjson::SUCCESS) {
    return {};
  }
  auto positions = std::vector<std::int64_t>{};
  for (const auto entry : entries) {
    if (into.size() >= MAX_SUBSTASKS) {
      return std::unexpected(refuse("the specification states more than " +
                                    std::to_string(MAX_SUBSTASKS) + " subtasks"));
    }
    auto subtask = simdjson::dom::object{};
    if (entry.get_object().get(subtask) != simdjson::SUCCESS) {
      return std::unexpected(refuse("a subtask is not a JSON object"));
    }
    const auto position = detail::field_integer(subtask, "position");
    if (!position) {
      return std::unexpected(refuse("a subtask names no position"));
    }
    if (*position <= 0) {
      return std::unexpected(refuse("subtask position " + std::to_string(*position) +
                                    " is not positive"));
    }
    if (*position > std::numeric_limits<std::int32_t>::max()) {
      return std::unexpected(refuse("subtask position " + std::to_string(*position) +
                                    " is above the 32-bit position limit"));
    }
    if (std::find(positions.begin(), positions.end(), *position) != positions.end()) {
      return std::unexpected(refuse("subtask position " + std::to_string(*position) +
                                    " is repeated; every subtask has one unique positive position"));
    }
    positions.push_back(*position);
    // The points are not typed any more: a group states which class of method earns it, and the pipeline derives
    // what it is worth from the weights in content. A class left out gives the group no score.
    const auto method_class = detail::field_text(subtask, "method_class");
    if (!method_class || detail::trimmed(*method_class).empty()) {
      return std::unexpected(refuse("subtask " + std::to_string(*position) + " names no method class"));
    }
    auto bounds = cms::SubtaskBounds{};
    for (const auto& [name, target] : {std::pair{"min_n", &bounds.min_n}, std::pair{"max_n", &bounds.max_n},
                                       std::pair{"value_min", &bounds.value_min},
                                       std::pair{"value_max", &bounds.value_max}}) {
      const auto value = bound_member(subtask, name);
      if (!value) {
        return std::unexpected(value.error());
      }
      *target = *value;
    }
    into.push_back(SubtaskConstraint{.position = static_cast<std::int32_t>(*position),
                                    .points = 0,
                                    .method_class = std::string{detail::trimmed(*method_class)},
                                    .bounds = bounds});
  }
  return {};
}

auto parse_specification_answer(std::string_view answer, const ModelCall& call,
                                std::string_view score_mode) -> Result<Step3Answer> {
  auto parsed = Step3Answer{};
  parsed.call = call;
  parsed.answer_json = std::string{answer};
  const auto used = detail::with_object(
      answer, "the specification answer", [&](const simdjson::dom::object& object) -> Result<void> {
        const auto input = detail::field_text(object, "input");
        const auto output = detail::field_text(object, "output");
        const auto shape = detail::field_text(object, "input_shape");
        auto missing = std::vector<std::string>{};
        if (!input) {
          missing.emplace_back("input");
        }
        if (!output) {
          missing.emplace_back("output");
        }
        if (!shape) {
          missing.emplace_back("input_shape");
        }
        if (!missing.empty()) {
          return std::unexpected(refuse("the specification answer is missing " + joined(missing)));
        }
        if (*shape != ARRAY_OF_INTEGERS) {
          return std::unexpected(refuse("the specification's input shape \"" + *shape +
                                        "\" is not one this step can sample; it samples \"n_then_values\""));
        }
        parsed.specification.input = *input;
        parsed.specification.output = *output;
        const auto bounds = read_bounds(object, parsed.specification.bounds);
        if (!bounds) {
          return std::unexpected(bounds.error());
        }
        const auto subtasks = read_subtasks(object, parsed.specification.subtasks);
        if (!subtasks) {
          return std::unexpected(subtasks.error());
        }
        // The task counts marks the way its operator set it to. Groups are only scored when the task scores by them,
        // so an answer that states groups for a task counting marks per case describes a task that cannot exist, and
        // the refusal says which setting stands in the way rather than only that the answer is wrong.
        if (!parsed.specification.subtasks.empty() && !score_mode.empty() && score_mode != SUBTASK_SCORE_MODE) {
          return std::unexpected(refuse("this task counts its marks by " + std::string{score_mode} +
                                        ", so it cannot carry the " +
                                        std::to_string(parsed.specification.subtasks.size()) +
                                        " groups this answer states; either it is set to " +
                                        std::string{SUBTASK_SCORE_MODE} + " or the answer states no groups"));
        }
        for (const auto& subtask : parsed.specification.subtasks) {
          if (const auto refused = cms::narrowing_refusal(subtask.bounds, parsed.specification.bounds);
              refused.has_value()) {
            return std::unexpected(refuse("subtask " + std::to_string(subtask.position) + ": " + *refused));
          }
        }
        // The points arrive from the weights once every group names its method class, and the pipeline checks then
        // that they add up to the whole score.
        const auto oracle = detail::field_text(object, "oracle");
        if (!oracle || oracle->empty()) {
          return std::unexpected(refuse("the specification answer carries no oracle program to check"));
        }
        parsed.oracle_source = *oracle;
        return {};
      });
  if (!used) {
    return std::unexpected(used.error());
  }
  return parsed;
}

auto specification_prompt(const CandidatePlan& chosen, std::string_view score_mode, std::string_view io)
    -> Result<std::string> {
  const auto framed = frame_data(ModelData{.label = "the chosen plan", .text = chosen.plan_json});
  const auto format =
      frame_data(ModelData{.label = "the format the teacher asked for", .text = std::string{io}});
  if (!framed) {
    return std::unexpected(framed.error());
  }
  if (!format) {
    return std::unexpected(format.error());
  }
  return "You are step 3 of a task-generation pipeline. The chosen plan is below as data, and so is the input and\n"
         "output format the teacher asked for. Read both into a specification, and write a brute-force oracle\n"
         "program that answers that specification exactly.\n\n" +
         *framed + "\n" + *format +
         "\n\nAnswer with one JSON object and nothing else:\n"
         "{\"input\": \"<what the program reads, in words>\",\n"
         " \"output\": \"<what it writes, in words>\",\n"
         " \"input_shape\": \"n_then_values\",\n"
         " \"bounds\": {\"min_n\": <int>, \"max_n\": <int>, \"value_min\": <int>, \"value_max\": <int>},\n"
         " \"subtasks\": [{\"position\": <int>, \"method_class\": <one of the ten forms>, \"min_n\": <int?>,\n"
         "               \"max_n\": <int?>, \"value_min\": <int?>, \"value_max\": <int?>}],\n"
         "               \"value_min\": <int?>, \"value_max\": <int?>}],\n"
         " \"oracle\": \"<a complete C++17 program: reads the input shape, prints the answer>\"}\n"
         "A subtask's bounds narrow the task's own: every field is optional and an absent field is the task's value,\n"
         "but a group that names no bound at all admits every case the task admits, so it is refused: at least one\n"
         "of min_n, max_n, value_min or value_max must be narrower than the task's own, and a bound equal to it is\n"
         "no narrowing. No field may leave the task's bound.\n"
         "Leave out a bound the group does not narrow, instead of writing null or a string in its place: a null is\n"
         "refused, because a reader cannot tell it from a bound the group never had.\n"
         "With a task admitting 1 <= n <= 200000 and values -1000000000..1000000000, the group\n"
         "{\"position\": 1, \"method_class\": \"O(n^2)\", \"max_n\": 1000} stands: 1000 is strictly below 200000.\n"
         "A group that restates the task's own max_n 200000 is refused: it names no narrowing at all.\n"
         "So give every group its own max_n below the task's max_n (for example 100, 1000 or 100000),\n"
         "not the task's max_n: the group is the weaker plan, and its cost class is that plan's.\n"
         "Every subtask names the cost class of the method that earns it, written exactly as one of O(1), O(log n),\n"
         "O(n), O(n log n), O(n log^2 n), O(n^2), O(n^2 log n), O(n^3), O(n sqrt n) or O(2^n). Do not state points:\n"
         "what a group is worth is derived from that class and the weights in content, not chosen by you.\n" +
         (score_mode.empty() || score_mode == SUBTASK_SCORE_MODE
              ? std::string{"This task is scored by its groups, so state at least one subtask.\n"}
              : std::string{"This task counts its marks by "} + std::string{score_mode} +
                    ", so it carries no groups: write an empty subtasks array, because a group it cannot score is a\n"
                    "row nobody can be graded on.\n");
}

auto specify_step3(ModelClient& client, const CandidatePlan& chosen, std::string_view score_mode,
                   std::string_view io, std::int64_t base_time_ms) -> Result<Step3Answer> {
  const auto prompt = specification_prompt(chosen, score_mode, io);
  if (!prompt) {
    return std::unexpected(prompt.error());
  }
  auto answer = Result<Step3Answer>{std::unexpected(Error::make(ErrorCode::unavailable, "no answer yet"))};
  auto asked = std::string{*prompt};
  for (std::size_t attempt = 1; attempt <= MAX_ANSWERS_PER_SPECIFICATION; ++attempt) {
    const auto completion = ask_again(client, asked);
    if (!completion) {
      return std::unexpected(completion.error());
    }
    answer = parse_specification_answer(completion->text, completion->call, score_mode);
    if (answer) {
      break;
    }
    asked = detail::with_refusal(*prompt, answer.error().message);
  }
  if (!answer) {
    return std::unexpected(answer.error());
  }
  const auto limit = derive_limit(chosen.intended_complexity, answer->specification.bounds, base_time_ms);
  if (!limit) {
    return std::unexpected(limit.error());
  }
  answer->limit = *limit;
  return answer;
}

}  // namespace cms::generate
