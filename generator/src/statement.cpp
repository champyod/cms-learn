#include <cms/generate/sampler.hpp>
#include <cms/generate/statement.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <unistd.h>

#include <simdjson.h>

#include "json.hpp"
#include "text.hpp"

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/transaction.hpp>
#include <cms/generate/artefact.hpp>
#include <cms/generate/data_frame.hpp>
#include <cms/object_store.hpp>

namespace cms::generate {
namespace {

using simdjson::dom::object;

struct SectionName {
  std::string_view key;
  std::string_view heading;
};

constexpr std::array<SectionName, 6> SECTIONS{{
    {"task", "Task"},
    {"input", "Input"},
    {"output", "Output"},
    {"constraints", "Constraints"},
    {"example", "Example"},
    {"scoring", "Scoring"},
}};

/// @brief The places a situation may be told through. The job's own number chooses one, so two tasks never share one.
constexpr std::array<std::string_view, 8> SETTINGS{
    "a market stall", "a bus depot", "a hospital ward", "a building site",
    "a football league", "a bakery", "a weather station", "a post office"};

constexpr std::string_view TRAP_KEY = "trap";

auto refuse(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto trimmed(std::string_view text) -> std::string_view {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

template <typename Sections>
auto section_at(Sections& sections, std::size_t index) -> decltype(auto) {
  switch (index) {
    case 0:
      return (sections.task);
    case 1:
      return (sections.input);
    case 2:
      return (sections.output);
    case 3:
      return (sections.constraints);
    case 4:
      return (sections.example);
    default:
      return (sections.scoring);
  }
}

auto constraints_text(const Specification& specification) -> std::string {
  auto text = std::to_string(specification.bounds.min_n) + " <= n <= " +
              std::to_string(specification.bounds.max_n) + "\n";
  text += "each value between " + std::to_string(specification.bounds.value_min) + " and " +
          std::to_string(specification.bounds.value_max) + "\n";
  text += "the smallest case reads n = " + std::to_string(specification.bounds.min_n) + "\n";
  for (const auto& subtask : specification.subtasks) {
    text += "subtask " + std::to_string(subtask.position) + ": " + cms::bounds_text(subtask.bounds) + "\n";
  }
  return text;
}

auto framed(std::string_view label, std::string_view text) -> Result<std::string> {
  return frame_data(ModelData{.label = std::string{label}, .text = std::string{text}});
}

/// @return Whether @p text carries a decimal digit, ASCII or Thai, which ADR 0034 §3 keeps out of the example's
/// prose because every number there is machine-derived.
auto has_number(std::string_view text) -> bool {
  for (std::size_t index = 0; index < text.size(); ++index) {
    const auto byte = static_cast<unsigned char>(text[index]);
    if (byte >= '0' && byte <= '9') {
      return true;
    }
    if (byte == 0xE0U && index + 2 < text.size() && static_cast<unsigned char>(text[index + 1]) == 0xB9U) {
      const auto third = static_cast<unsigned char>(text[index + 2]);
      if (third >= 0x90U && third <= 0x99U) {
        return true;
      }
    }
  }
  return false;
}

auto example_block(const ExamplePair& example) -> std::string {
  return "Input:\n\n```\n" + example.input + "```\n\nOutput:\n\n```\n" + example.answer + "```\n";
}

auto row_of(const LocalizedStatement& statement, const ExamplePair& example, std::string_view kind)
    -> std::string {
  return kind == TITLE_KIND ? statement.title : render_statement(statement, example);
}

auto artefacts_for(const Step4Answer& answer, const OracleCheck& oracle, const LeakProof& proof)
    -> Result<std::vector<Artefact>> {
  auto missing = std::string{};
  if (!proof.is_brief_checked) {
    missing = "check:brief-leak";
  }
  if (!proof.is_algo_checked) {
    missing += missing.empty() ? "check:algo-leak" : " and check:algo-leak";
  }
  if (!missing.empty()) {
    return std::unexpected(refuse("the statement rows are refused: " + missing +
                                  (missing.find(" and ") == std::string::npos ? " has" : " have") +
                                  " not run over them"));
  }
  if (answer.statements.empty()) {
    return std::unexpected(refuse("the answer carries no statement to record"));
  }
  if (answer.statements.size() != answer.calls.size() ||
      answer.statements.size() != answer.answer_json.size()) {
    return std::unexpected(refuse("the step recorded " + std::to_string(answer.statements.size()) +
                                  " statements, " + std::to_string(answer.calls.size()) + " calls and " +
                                  std::to_string(answer.answer_json.size()) + " answers"));
  }
  if (answer.example.input != oracle.smallest_input || answer.example.answer != oracle.answer) {
    return std::unexpected(refuse("the example is not the bytes the brute-force program printed for the smallest "
                                  "case the bounds allow (ADR 0034 §3)"));
  }
  auto artefacts = std::vector<Artefact>{};
  artefacts.reserve(answer.statements.size() * 2);
  for (std::size_t index = 0; index < answer.statements.size(); ++index) {
    const auto& statement = answer.statements[index];
    if (!is_locale_tag(statement.locale)) {
      return std::unexpected(refuse("a statement is written for a locale whose tag \"" + statement.locale +
                                    "\" is not lowercase letters, digits and dashes"));
    }
    for (std::size_t other = 0; other < index; ++other) {
      if (answer.statements[other].locale == statement.locale) {
        return std::unexpected(refuse("two statements carry the locale \"" + statement.locale +
                                      "\"; one locale is one statement"));
      }
    }
    if (trimmed(statement.title).empty()) {
      return std::unexpected(refuse("the " + statement.locale + " statement carries no title"));
    }
    for (std::size_t section = 0; section < SECTIONS.size(); ++section) {
      const auto& prose = section_at(statement.sections, section);
      if (trimmed(prose).empty()) {
        return std::unexpected(refuse("the " + statement.locale + " statement has a blank section \"" +
                                      std::string{SECTIONS[section].key} + "\""));
      }
      if (SECTIONS[section].key == "example" && has_number(prose)) {
        return std::unexpected(refuse("the " + statement.locale +
                                      " statement's example section carries a number; ADR 0034 §3 makes the "
                                      "example's bytes machine-derived and the prose around it number-free"));
      }
    }
    for (const auto kind : {TITLE_KIND, STATEMENT_KIND}) {
      artefacts.push_back(Artefact{.step = STATEMENT_STEP,
                                   .kind = std::string{kind},
                                   .locale = statement.locale,
                                   .home = ArtefactHome::row,
                                   .object_key = {},
                                   .bytes = row_of(statement, answer.example, kind),
                                   .call = answer.calls[index]});
    }
    artefacts.push_back(Artefact{.step = STATEMENT_STEP,
                                 .kind = std::string{ANSWER_KIND},
                                 .locale = statement.locale,
                                 .home = ArtefactHome::row,
                                 .object_key = {},
                                 .bytes = answer.answer_json[index],
                                 .call = answer.calls[index]});
  }
  return artefacts;
}

auto write_file(const std::filesystem::path& file, std::string_view text) -> Result<void> {
  auto stream = std::ofstream{file, std::ios::trunc | std::ios::binary};
  stream << text;
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the leak check's temporary copy could not be written: " + file.string()));
  }
  return {};
}

}  // namespace

auto is_locale_tag(std::string_view locale) -> bool {
  if (locale.empty()) {
    return false;
  }
  for (const auto character : locale) {
    const auto is_lower = character >= 'a' && character <= 'z';
    const auto is_digit = character >= '0' && character <= '9';
    if (!is_lower && !is_digit && character != '-') {
      return false;
    }
  }
  return true;
}

auto render_statement(const LocalizedStatement& statement, const ExamplePair& example) -> std::string {
  auto markdown = "# " + statement.title + "\n";
  for (std::size_t index = 0; index < SECTIONS.size(); ++index) {
    markdown += "\n## " + std::string{SECTIONS[index].heading} + "\n\n";
    markdown += section_at(statement.sections, index);
    markdown += '\n';
    if (SECTIONS[index].key == "example") {
      markdown += '\n';
      markdown += example_block(example);
    }
  }
  return markdown;
}

auto read_statement_request(::drogon::orm::DbClient& client, std::int64_t job_id) -> Result<StatementRequest> {
  try {
    auto transaction = cms::db::Transaction{client};
    auto found = std::optional<StatementRequest>{};
    for (const auto& row : transaction.connection()(
             sqlpp::select(cms::db::generationJobs.brief, cms::db::generationJobs.description)
                 .from(cms::db::generationJobs)
                 .where(cms::db::generationJobs.id == job_id))) {
      found = StatementRequest{.brief = std::string{row.brief}, .description = std::string{row.description}};
    }
    transaction.commit();
    if (!found) {
      return std::unexpected(Error::make(ErrorCode::not_found, "no generation job " + std::to_string(job_id)));
    }
    if (trimmed(found->brief).empty() && trimmed(found->description).empty()) {
      return std::unexpected(refuse("generation job " + std::to_string(job_id) +
                                    " stores no request: brief and description are empty, so there is nothing to "
                                    "compare a statement against"));
    }
    if (trimmed(found->brief).empty()) {
      return std::unexpected(refuse("generation job " + std::to_string(job_id) +
                                    " stores no brief; ADR 0036 §2 writes it when the job is created"));
    }
    if (trimmed(found->description).empty()) {
      return std::unexpected(refuse("generation job " + std::to_string(job_id) +
                                    " stores no description; ADR 0036 §2 writes it when the job is created"));
    }
    return *found;
  } catch (const std::exception& failure) {
    return std::unexpected(Error::make(ErrorCode::unavailable, failure.what()));
  }
}

auto trap_sentence(std::string_view plan_json) -> Result<std::string> {
  auto trap = std::string{};
  const auto used = detail::with_object(plan_json, "the chosen plan", [&](const object& plan) -> Result<void> {
    const auto read = detail::field_text(plan, TRAP_KEY);
    if (!read || trimmed(*read).empty()) {
      return std::unexpected(refuse("the chosen plan carries no trap sentence (key \"trap\"); ADR 0036 §3 makes "
                                    "the plan the one place it can come from, so a plan without one is refused "
                                    "rather than guessed"));
    }
    trap = std::string{trimmed(*read)};
    return {};
  });
  if (!used) {
    return std::unexpected(used.error());
  }
  return trap;
}

auto plan_field_sentence(std::string_view plan_json, std::string_view key, std::string_view missing) -> Result<std::string> {
  auto value = std::string{};
  const auto used = detail::with_object(plan_json, "the chosen plan", [&](const object& plan) -> Result<void> {
    const auto read = detail::field_text(plan, key);
    if (!read || trimmed(*read).empty()) {
      return std::unexpected(refuse(missing));
    }
    value = std::string{trimmed(*read)};
    return {};
  });
  if (!used) {
    return std::unexpected(used.error());
  }
  return value;
}

auto setting_sentence(std::string_view plan_json) -> Result<std::string> {
  return plan_field_sentence(plan_json, "setting",
                             "the chosen plan carries no setting (key \"setting\"); the research step has "
                             "nothing to research, so it is refused rather than guessed");
}

auto setting_names_sentence(std::string_view plan_json) -> Result<std::string> {
  return plan_field_sentence(plan_json, "setting_names",
                             "the chosen plan carries no setting names (key \"setting_names\"); the research "
                             "step has no words to research from, so it is refused rather than guessed");
}


auto read_technique_names(const std::filesystem::path& vocabulary, std::string_view id) -> Result<TechniqueNames> {
  auto stream = std::ifstream{vocabulary, std::ios::binary};
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "the topic vocabulary cannot be read: " + vocabulary.string()));
  }
  auto buffer = std::ostringstream{};
  buffer << stream.rdbuf();
  const auto text = buffer.str();
  const auto padded = simdjson::padded_string{text};
  auto parser = simdjson::dom::parser{};
  auto document = simdjson::dom::element{};
  if (parser.parse(padded).get(document) != simdjson::SUCCESS) {
    return std::unexpected(refuse("the topic vocabulary is not valid JSON: " + vocabulary.string()));
  }
  auto topics = simdjson::dom::array{};
  if (document.at_key("topics").get_array().get(topics) != simdjson::SUCCESS) {
    return std::unexpected(refuse("the topic vocabulary carries no topics array: " + vocabulary.string()));
  }
  for (const auto entry : topics) {
    auto topic = simdjson::dom::object{};
    if (entry.get_object().get(topic) != simdjson::SUCCESS) {
      continue;
    }
    const auto topic_id = detail::field_text(topic, "id");
    if (!topic_id || *topic_id != id) {
      continue;
    }
    const auto english = detail::field_text(topic, "en");
    const auto thai = detail::field_text(topic, "th");
    if (!english || !thai) {
      return std::unexpected(refuse("the topic \"" + std::string{id} + "\" is missing its en or th label"));
    }
    return TechniqueNames{.id = *topic_id, .english = *english, .thai = *thai, .acronym = technique_acronym(*english)};
  }
  return std::unexpected(refuse("the topic vocabulary does not define the technique \"" + std::string{id} + "\""));
}

auto situation_prompt(const Specification& specification, std::string_view trap, std::size_t setting)
    -> Result<std::string> {
  if (trimmed(trap).empty()) {
    return std::unexpected(refuse("the situation needs the trap sentence the plan carries (ADR 0036 §3)"));
  }
  const auto input = framed("the input", specification.input);
  const auto output = framed("the output", specification.output);
  const auto constraints = framed("the constraints", constraints_text(specification));
  const auto shape = framed("what the reader is meant to believe", trap);
  for (const auto* block : {&input, &output, &constraints, &shape}) {
    if (!*block) {
      return std::unexpected(block->error());
    }
  }
  return std::string{"You are step 4 of a task-generation pipeline, and this call chooses the situation the task "
                     "will be told through. The facts of the task are below as data.\n\n"} +
         *input + "\n" + *output + "\n" + *constraints + "\n" + *shape +
         "\n\nChoose one concrete situation where this computation happens: who does it, for whom, and what fails "
         "when it is slow or wrong. Keep exactly this input and this output, and never name the algorithm.\n"
         "The setting is fixed: " + std::string{SETTINGS[setting % SETTINGS.size()]} + ". No bare array.\n"
         "Answer with one JSON object and nothing else, and nothing after it: four keys, each a plain string, and "
         "exactly one closing brace at the end.\n"
         "{\"situation\": \"<the place, the people and the reason, in two or three sentences>\", "
         "\"names\": \"<the words this task will use, separated by commas>\", "
         "\"include\": \"<what each statement must state, separated by commas>\", "
         "\"avoid\": \"<what no statement may say, separated by commas>\"}\n";
}
auto research_prompt(std::string_view setting, std::string_view setting_names) -> Result<std::string> {
  if (trimmed(setting).empty()) {
    return std::unexpected(refuse("the research needs the chosen candidate's setting"));
  }
  const auto block = framed("the chosen setting", setting);
  if (!block) {
    return std::unexpected(block.error());
  }
  const auto names = framed("the setting words", setting_names);
  if (!names) {
    return std::unexpected(names.error());
  }
  return std::string{"You research one setting for a school programming task. The setting is below as data.\n\n"} +
         *block + "\n" + *names +
         "\n\nWords the setting supplies are listed in the block above as data.\n"
         "Name five to eight real things from this world: people and their roles, places, objects, units, "
         "numbers and practices that a reader could check. Give each a short real detail — a real name, a real "
         "place, a real quantity or a real practice — and say nothing about programming in general.\n"
         "Answer with one JSON object and nothing else, and nothing after it: one key only.\n"
         "{\"facts\": \"<the real detail, in sentences>\"}\n";
}

auto parse_research_answer(std::string_view answer) -> Result<std::string> {
  auto facts = std::string{};
  const auto used = detail::with_object(
      answer, "the research answer", [&](const simdjson::dom::object& body) -> Result<void> {
        const auto read = detail::field_text(body, "facts");
        if (!read || trimmed(*read).empty()) {
          return std::unexpected(refuse("the research answer carries no facts"));
        }
        facts = std::string{trimmed(*read)};
        return {};
      });
  if (!used) {
    return std::unexpected(used.error());
  }
  return facts;
}


auto parse_situation_answer(std::string_view answer) -> Result<Situation> {
  auto situation = Situation{};
  const auto used = detail::with_object(
      answer, "the situation answer", [&](const simdjson::dom::object& body) -> Result<void> {
        const auto story = detail::field_text(body, "situation");
        if (!story || trimmed(*story).empty()) {
          return std::unexpected(refuse("the situation answer carries no situation"));
        }
        situation.story = std::string{trimmed(*story)};
        const auto read_list = [&](std::string_view key, std::vector<std::string>& into) -> Result<void> {
          const auto value = detail::field_text(body, key);
          if (!value || trimmed(*value).empty()) {
            return std::unexpected(refuse(std::string{"the situation answer carries no "} + std::string{key}));
          }
          auto piece = std::string{};
          for (const auto character : std::string_view{*value}) {
            if (character == ',') {
              if (!piece.empty()) {
                into.push_back(piece);
              }
              piece.clear();
              continue;
            }
            piece.push_back(character);
          }
          if (!trimmed(piece).empty()) {
            into.push_back(std::string{trimmed(piece)});
          }
          return {};
        };
        if (const auto names = read_list("names", situation.names); !names) {
          return names;
        }
        if (const auto states = read_list("include", situation.states); !states) {
          return states;
        }
        if (const auto avoids = read_list("avoid", situation.avoids); !avoids) {
          return avoids;
        }
        return {};
      });
  if (!used) {
    return std::unexpected(used.error());
  }
  return situation;
}

auto statement_prompt(const Specification& specification, std::string_view trap,
                      const LocaleDeclaration& locale, const Situation& situation) -> Result<std::string> {
  if (!is_locale_tag(locale.tag) || trimmed(locale.name).empty()) {
    return std::unexpected(refuse("step 4 cannot write a statement for the locale \"" + locale.tag +
                                  "\": a locale needs a tag and the language's own name"));
  }
  if (trimmed(trap).empty()) {
    return std::unexpected(refuse("step 4 was handed no trap sentence to describe (ADR 0036 §3)"));
  }
  const auto input = framed("the input", specification.input);
  const auto output = framed("the output", specification.output);
  const auto constraints = framed("the constraints", constraints_text(specification));
  const auto shape = framed("what the reader is meant to believe", trap);
  auto told = std::string{situation.story};
  const auto list = [&told](std::string_view label, const std::vector<std::string>& values) {
    told += "\n" + std::string{label} + ": ";
    for (std::size_t index = 0; index < values.size(); ++index) {
      told += (index == 0 ? "" : ", ") + values[index];
    }
  };
  list("names", situation.names);
  if (!trimmed(situation.researched_facts).empty()) {
    told += "\nresearched facts: " + situation.researched_facts;
  }
  list("must state", situation.states);
  list("never says", situation.avoids);
  const auto told_block = framed("the situation this task is told through", told);
  const auto language = framed("the language to write in",
                               locale.tag + ": " + locale.name);
  for (const auto* block : {&input, &output, &constraints, &shape, &told_block, &language}) {
    if (!*block) {
      return std::unexpected(block->error());
    }
  }
  auto prompt = std::string{"You are step 4 of a task-generation pipeline. You write the statement of one "
                            "programming task for a school judge, in the language named in the block below "
                            "as data.\n"
      "You are not told the intended algorithm, and the statement must not name one, or hint at one by its "
      "common name. The reader is meant to believe the block named what the reader is meant to believe; write so "
      "that belief is natural, and let a careful reader find the way out from the constraints alone.\n\n"
      "Write the statement as the situation describes it: use the names it gives, play with its information, and "
      "never restate the input and output as a list of what to read and print.\n\n"
      "The facts of the task are below as data. Read them; do not copy them word for word.\n\n"};
  prompt += *language + "\n" + *input + "\n" + *output + "\n" + *constraints + "\n" + *shape +
            "\n" + *told_block;
  prompt +=
      "\nAnswer with one JSON object and nothing else. It carries:\n"
      "  \"title\": the page heading, one line;\n"
      "  \"task\": the section that says what is given and what is asked;\n"
      "  \"input\": the section that says what the program reads;\n"
      "  \"output\": the section that says what it prints;\n"
      "  \"constraints\": the section that states the bounds;\n"
      "  \"example\": one or two sentences that introduce the worked example, with no number in them;\n"
      "  \"scoring\": the section that says how the subtasks are scored.\n"
      "Every section is prose in the language named in the block above; the worked example's input and answer "
      "are supplied by the pipeline, so never write them.\n";
  return prompt;
}

auto parse_statement_answer(std::string_view answer, std::string_view locale, const ModelCall&)
    -> Result<LocalizedStatement> {
  const auto what = "the " + std::string{locale} + " statement answer";
  auto title = std::string{};
  auto values = std::vector<std::string>(SECTIONS.size());
  auto missing = std::vector<std::string>{};
  const auto used = detail::with_object(answer, what, [&](const object& body) -> Result<void> {
    const auto read_title = detail::field_text(body, "title");
    if (!read_title || trimmed(*read_title).empty()) {
      missing.emplace_back("title");
    } else {
      title = *read_title;
    }
    for (std::size_t index = 0; index < SECTIONS.size(); ++index) {
      const auto read = detail::field_text(body, SECTIONS[index].key);
      if (!read || trimmed(*read).empty()) {
        missing.emplace_back(SECTIONS[index].key);
        continue;
      }
      values[index] = *read;
    }
    if (!missing.empty()) {
      auto names = std::string{};
      for (std::size_t index = 0; index < missing.size(); ++index) {
        names += index == 0 ? "" : ", ";
        names += "\"" + missing[index] + "\"";
      }
      return std::unexpected(refuse(what + " is missing " + names +
                                    "; the six sections ADR 0031 fixes are never padded"));
    }
    return {};
  });
  if (!used) {
    return std::unexpected(used.error());
  }
  auto parsed = LocalizedStatement{.locale = std::string{locale}, .title = std::move(title), .sections = {}};
  for (std::size_t index = 0; index < SECTIONS.size(); ++index) {
    section_at(parsed.sections, index) = std::move(values[index]);
  }
  return parsed;
}

/// @brief Asks @p prompt once more with the refusal sentence, for a call whose first answer did not parse.
/// @param refusal The sentence the first parse gave, which the second ask carries.
/// @return The parsed answer of the second ask, or its refusal or transport failure.
template <typename Parse>
auto ask_parsed(ModelClient& client, std::string_view prompt, std::string_view refusal, Parse parse)
    -> decltype(parse({})) {
  const auto completion = ask_again(client, detail::with_refusal(prompt, refusal));
  if (!completion) {
    return std::unexpected(completion.error());
  }
  return parse(completion->text);
}

auto write_statement(ModelClient& client, const StatementInput& input, const OracleCheck& oracle_check)
    -> Result<Step4Answer> {
  if (input.locales.empty()) {
    return std::unexpected(refuse("step 4 was asked for no locale; a task ships at least one"));
  }
  auto has_english = false;
  for (std::size_t index = 0; index < input.locales.size(); ++index) {
    const auto& declaration = input.locales[index];
    if (!is_locale_tag(declaration.tag) || trimmed(declaration.name).empty()) {
      return std::unexpected(refuse("step 4 was handed the locale \"" + declaration.tag +
                                    "\" without a tag and the language's own name"));
    }
    if (declaration.tag == ENGLISH_LOCALE) {
      has_english = true;
    }
    for (std::size_t other = 0; other < index; ++other) {
      if (input.locales[other].tag == declaration.tag) {
        return std::unexpected(refuse("step 4 was asked for the locale \"" + declaration.tag +
                                      "\" twice; one locale is one statement"));
      }
    }
  }
  if (!has_english) {
    return std::unexpected(refuse("the declared locales carry no \"" + std::string{ENGLISH_LOCALE} +
                                  "\"; ADR 0014 makes English the one language a task always ships"));
  }
  if (trimmed(oracle_check.smallest_input).empty() || trimmed(oracle_check.answer).empty()) {
    return std::unexpected(refuse("the oracle check carries no smallest case or no answer to show as the example"));
  }
  const auto smallest = smallest_case(input.specification.bounds);
  if (!smallest) {
    return std::unexpected(smallest.error());
  }
  if (smallest->input != oracle_check.smallest_input) {
    return std::unexpected(refuse("the oracle was checked on a case the bounds do not name: the bounds sample \"" +
                                  smallest->input + "\", the check ran on \"" + oracle_check.smallest_input + "\""));
  }
  if (trimmed(input.candidate_setting).empty()) {
    return std::unexpected(refuse("step 4 was handed no chosen setting; the situation cannot be researched"));
  }
  if (const auto named = named_technique(input.trap, input.technique)) {
    return std::unexpected(refuse("the trap sentence names the technique \"" + *named +
                                  "\"; a plan whose trap cannot be described without the name is refused rather "
                                  "than guessed (ADR 0036 §3)"));
  }
  const auto research_asked = research_prompt(input.candidate_setting, input.candidate_setting_names);
  if (!research_asked) {
    return std::unexpected(research_asked.error());
  }
  const auto asked = situation_prompt(input.specification, input.trap, input.setting);
  if (!asked) {
    return std::unexpected(asked.error());
  }
  const auto first = ask_all(client, {*research_asked, *asked});
  if (!first) {
    return std::unexpected(first.error());
  }
  auto facts = parse_research_answer((*first)[0].text);
  if (!facts) {
    facts = ask_parsed(client, *research_asked, facts.error().message, parse_research_answer);
    if (!facts) {
      return std::unexpected(facts.error());
    }
  }
  auto situation = parse_situation_answer((*first)[1].text);
  if (!situation) {
    situation = ask_parsed(client, *asked, situation.error().message, parse_situation_answer);
    if (!situation) {
      return std::unexpected(situation.error());
    }
  }
  situation->researched_facts = *facts;
  auto prompts = std::vector<std::string>{};
  prompts.reserve(input.locales.size());
  for (const auto& declaration : input.locales) {
    const auto prompt = statement_prompt(input.specification, input.trap, declaration, *situation);
    if (!prompt) {
      return std::unexpected(prompt.error());
    }
    prompts.push_back(*prompt);
  }
  const auto written = ask_all(client, prompts);
  if (!written) {
    return std::unexpected(written.error());
  }
  auto answer = Step4Answer{.statements = {},
                            .example = ExamplePair{.input = oracle_check.smallest_input, .answer = oracle_check.answer},
                            .answer_json = {},
                            .calls = {},
                            .research_answer = (*first)[0].text,
                            .research_call = (*first)[0].call};
  for (std::size_t index = 0; index < written->size(); ++index) {
    auto statement = parse_statement_answer((*written)[index].text, input.locales[index].tag, (*written)[index].call);
    if (!statement) {
      return std::unexpected(statement.error());
    }
    answer.statements.push_back(std::move(*statement));
    answer.answer_json.push_back((*written)[index].text);
    answer.calls.push_back((*written)[index].call);
  }
  return answer;
}

auto MemoryStatementSink::record(std::int64_t job_id, const Step4Answer& answer, const OracleCheck& oracle,
                                 const LeakProof& proof) -> Result<std::size_t> {
  const auto artefacts = artefacts_for(answer, oracle, proof);
  if (!artefacts) {
    return std::unexpected(artefacts.error());
  }
  job_id_ = job_id;
  rows_.clear();
  for (const auto& artefact : *artefacts) {
    rows_.push_back(RecordedStatement{.step = artefact.step,
                                      .kind = artefact.kind,
                                      .locale = artefact.locale,
                                      .bytes = artefact.bytes,
                                      .call = artefact.call});
  }
  return rows_.size();
}

SqlStatementSink::SqlStatementSink(::drogon::orm::DbClient& client, cms::store::ObjectStore& store)
    : client_(client), store_(store) {}

auto SqlStatementSink::record(std::int64_t job_id, const Step4Answer& answer, const OracleCheck& oracle,
                              const LeakProof& proof) -> Result<std::size_t> {
  const auto artefacts = artefacts_for(answer, oracle, proof);
  if (!artefacts) {
    return std::unexpected(artefacts.error());
  }
  auto sink = SqlArtefactSink{client_, store_};
  const auto written = sink.record(job_id, *artefacts);
  if (!written) {
    return std::unexpected(written.error());
  }
  for (const auto& statement : answer.statements) {
    const auto back = read_artefact(client_, store_, job_id, STATEMENT_STEP, STATEMENT_KIND, statement.locale);
    if (!back) {
      return std::unexpected(back.error());
    }
    if (back->bytes != render_statement(statement, answer.example)) {
      return std::unexpected(Error::make(ErrorCode::conflict,
                                         "the " + statement.locale +
                                             " statement read back is not the statement that was written"));
    }
  }
  return *written;
}

LeakWorkspace::LeakWorkspace(std::filesystem::path directory) : directory_(std::move(directory)) {}

LeakWorkspace::LeakWorkspace(LeakWorkspace&& other) noexcept : directory_(std::move(other.directory_)) {
  other.directory_.clear();
}

auto LeakWorkspace::operator=(LeakWorkspace&& other) noexcept -> LeakWorkspace& {
  if (this != &other) {
    remove();
    directory_ = std::move(other.directory_);
    other.directory_.clear();
  }
  return *this;
}

LeakWorkspace::~LeakWorkspace() {
  remove();
}

auto LeakWorkspace::create() -> Result<LeakWorkspace> {
  auto error = std::error_code{};
  const auto base = std::filesystem::temp_directory_path(error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the leak check's temporary directory cannot be found: " + error.message()));
  }
  const auto directory =
      base / ("cms-leak-" + std::to_string(static_cast<long>(getpid())) + "-" +
              std::to_string(std::filesystem::file_time_type::clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(directory, error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the leak check's temporary directory cannot be made: " + error.message()));
  }
  return LeakWorkspace{directory};
}

auto LeakWorkspace::write(const StatementRequest& request) -> Result<void> {
  if (trimmed(request.brief).empty()) {
    return std::unexpected(
        refuse("the request carries no brief, so the leak check has nothing to compare against"));
  }
  if (trimmed(request.description).empty()) {
    return std::unexpected(
        refuse("the request carries no description, so the leak check has nothing to compare against"));
  }
  const auto brief = write_file(directory_ / leak_file::BRIEF, request.brief);
  if (!brief) {
    return brief;
  }
  return write_file(directory_ / leak_file::DESCRIPTION, request.description);
}

auto LeakWorkspace::write(const PlanTexts& plan) -> Result<void> {
  const std::array<std::pair<std::string_view, const std::string*>, 4> files{{
      {leak_file::PLAN_APPROACH, &plan.approach},
      {leak_file::PLAN_COMPLEXITY, &plan.intended_complexity},
      {leak_file::PLAN_BODY, &plan.plan},
      {leak_file::PLAN_REASON, &plan.reason},
  }};
  for (const auto& [name, text] : files) {
    const auto written = write_file(directory_ / name, *text);
    if (!written) {
      return written;
    }
  }
  return {};
}

auto LeakWorkspace::write(const TechniqueNames& technique) -> Result<void> {
  if (technique.id.empty()) {
    return std::unexpected(refuse("the technique the plan names is empty, so the algorithm check cannot run"));
  }
  return write_file(directory_ / leak_file::TECHNIQUE, technique.id);
}

auto LeakWorkspace::write(const Step4Answer& answer) -> Result<void> {
  auto locales = std::string{};
  for (const auto& statement : answer.statements) {
    locales += statement.locale + "\n";
  }
  const auto written_locales = write_file(directory_ / leak_file::LOCALES, locales);
  if (!written_locales) {
    return written_locales;
  }
  for (const auto& statement : answer.statements) {
    const auto title = write_file(directory_ / title_file(statement.locale), statement.title);
    if (!title) {
      return title;
    }
    const auto written =
        write_file(directory_ / statement_file(statement.locale), render_statement(statement, answer.example));
    if (!written) {
      return written;
    }
  }
  return {};
}

auto LeakWorkspace::path(std::string_view name) const -> std::string {
  return (directory_ / name).string();
}

auto LeakWorkspace::remove() -> void {
  if (directory_.empty()) {
    return;
  }
  auto error = std::error_code{};
  std::filesystem::remove_all(directory_, error);
  directory_.clear();
}

}  // namespace cms::generate
