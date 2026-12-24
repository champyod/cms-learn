#include <cms/generate/candidate.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json.hpp"
#include "text.hpp"

namespace cms::generate {
namespace {

using detail::trimmed;

auto named(std::string& message, std::string_view name) -> void {
  if (!message.empty()) {
    message += ", ";
  }
  message += name;
}

auto required_text(const simdjson::dom::object& answer, std::string_view name, std::string& wrong) -> std::string {
  const auto value = detail::field_text(answer, name);
  if (!value || trimmed(*value).empty()) {
    named(wrong, name);
  }
  return value ? std::string{trimmed(*value)} : std::string{};
}

auto required_topics(const simdjson::dom::object& answer, std::string& wrong) -> std::vector<std::string> {
  const auto listed = detail::field_string_array(answer, "topics_used");
  auto topics = std::vector<std::string>{};
  if (!listed) {
    named(wrong, "topics_used");
    return topics;
  }
  for (const auto& entry : *listed) {
    const auto topic = trimmed(entry);
    if (topic.empty()) {
      named(wrong, "topics_used");
      return {};
    }
    topics.emplace_back(topic);
  }
  if (topics.empty()) {
    named(wrong, "topics_used");
  }
  return topics;
}

auto read_candidate(const simdjson::dom::object& answer, CandidatePlan& candidate,
                    std::string_view what) -> Result<void> {
  auto wrong = std::string{};
  const auto approach = required_text(answer, "approach", wrong);
  const auto concept_text = required_text(answer, "technique_concept", wrong);
  const auto setting = required_text(answer, "setting", wrong);
  const auto setting_names = required_text(answer, "setting_names", wrong);
  const auto distinctive = required_text(answer, "why_distinct", wrong);
  const auto complexity = required_text(answer, "intended_complexity", wrong);
  if (!complexity.empty() && !detail::known_complexity_form(complexity)) {
    named(wrong, "intended_complexity (one of the ten forms)");
  }
  const auto fits = detail::field_bool(answer, "fits_bounds");
  if (!fits) {
    named(wrong, "fits_bounds");
  }
  const auto topics = required_topics(answer, wrong);
  if (!wrong.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string{what} +
            " must carry a non-blank approach, technique_concept, setting, setting_names and why_distinct, an "
            "intended_complexity that names one of the ten forms, a boolean fits_bounds and a non-empty "
            "topics_used array of topic names; this one is missing or has wrong: " +
            wrong));
  }
  candidate.approach = approach;
  candidate.intended_complexity = complexity;
  candidate.fits_bounds = *fits;
  candidate.technique_concept = concept_text;
  candidate.setting = setting;
  candidate.setting_names = setting_names;
  candidate.why_distinct = distinctive;
  candidate.topics_used = std::move(topics);
  candidate.plan_json = detail::minified(answer);
  return {};
}

}  // namespace

auto parse_candidate(const Completion& completion) -> Result<CandidatePlan> {
  auto candidate = CandidatePlan{.approach = {},
                                 .intended_complexity = {},
                                 .fits_bounds = false,
                                 .technique_concept = {},
                                 .setting = {},
                                 .setting_names = {},
                                 .why_distinct = {},
                                 .topics_used = {},
                                 .plan_json = {},
                                 .call = completion.call};
  const auto what = "the planner's answer for call " + std::to_string(completion.call.call_index + 1);
  const auto read = detail::with_object(completion.text, what, [&](const simdjson::dom::object& answer) {
    return read_candidate(answer, candidate, what);
  });
  if (!read) {
    return std::unexpected(read.error());
  }
  return candidate;
}

auto render_candidate(const CandidateRecord& record) -> std::string {
  auto block = "position " + std::to_string(record.position) + "\n";
  block += "approach: " + record.plan.approach + "\n";
  block += "technique concept: " + record.plan.technique_concept + "\n";
  block += "setting: " + record.plan.setting + "\n";
  block += "setting names: " + record.plan.setting_names + "\n";
  block += "why it differs: " + record.plan.why_distinct + "\n";
  block += "intended complexity: " + record.plan.intended_complexity + "\n";
  block += std::string{"fits the declared bounds: "} + (record.plan.fits_bounds ? "yes" : "no") + "\n";
  block += "plan: " + record.plan.plan_json + "\n";
  return block;
}

}  // namespace cms::generate
