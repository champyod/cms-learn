#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <cms/generate/data_frame.hpp>

namespace cms::generate::detail {

/// @return @p text without the spaces, tabs and newlines at either end.
[[nodiscard]] inline auto trimmed(std::string_view text) -> std::string_view {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

/// @brief @p text as the program it plainly is, with a code fence removed when the answer was wrapped in one.
///
/// A model asked for "the program and nothing else" sometimes still wraps it in a fence. The fence is formatting,
/// not part of what was written: it carries no instruction and no content, so removing it is not a guess about
/// what the answer meant, while leaving it in makes correct source fail to compile on its first line.
[[nodiscard]] inline auto unfenced(std::string_view text) -> std::string {
  const auto first = trimmed(text);
  if (!first.starts_with("```")) {
    return std::string{text};
  }
  const auto first_newline = first.find('\n');
  auto body = first_newline == std::string_view::npos ? std::string_view{} : first.substr(first_newline + 1);
  const auto closing = body.rfind("```");
  if (closing != std::string_view::npos) {
    body = body.substr(0, closing);
  }
  return std::string{trimmed(body)};
}

/// @return @p text as bounded data: a refusal may quote model output, so it is truncated and never pasted into
/// an instruction as wording of our own.
[[nodiscard]] inline auto bounded_refusal_text(std::string_view text) -> std::string {
  constexpr std::size_t MAX_REFUSAL_CHARACTERS = 600;
  auto bounded = std::string{};
  auto count = std::size_t{0};
  for (std::size_t index = 0; index < text.size();) {
    const auto byte = static_cast<unsigned char>(text[index]);
    const auto width = byte < 0x80U ? std::size_t{1} : (byte & 0xE0U) == 0xC0U ? std::size_t{2}
                       : (byte & 0xF0U) == 0xE0U ? std::size_t{3}
                       : (byte & 0xF8U) == 0xF0U ? std::size_t{4}
                                                  : std::size_t{1};
    if (count >= MAX_REFUSAL_CHARACTERS) {
      break;
    }
    const auto end = std::min(text.size(), index + width);
    if (text[index] == '<') {
      bounded.append("< ");
    } else {
      bounded.append(text.substr(index, end - index));
    }
    index = end;
    ++count;
  }
  return bounded;
}

/// @return @p prompt carrying the reason the previous answer was refused as framed data, so the next ask states the
/// same contract plus what broke. A retry that re-sends the identical prompt is a second guess, not a repair.
[[nodiscard]] inline auto with_refusal(std::string_view prompt, std::string_view refusal) -> std::string {
  const auto framed = frame_data(ModelData{.label = "the previous answer's refusal",
                                           .text = bounded_refusal_text(refusal)});
  return std::string{prompt} + "\n\nYour previous answer was refused. The reason is below as data.\n\n" +
         (framed ? *framed : std::string{"<<<BEGIN DATA: the previous answer's refusal>>>\nrefused\n<<<END DATA>>>"}) +
         "\nAnswer the same question again, and fix exactly that.";
}

/// @return @p text lowercased with every run of whitespace collapsed, so two spellings of one approach compare
/// equal. The comparison decides whether four candidates are four plans or one plan written four times.
[[nodiscard]] inline auto normalised(std::string_view text) -> std::string {
  auto folded = std::string{};
  folded.reserve(text.size());
  auto spaced = false;
  for (const auto character : trimmed(text)) {
    if (std::isspace(static_cast<unsigned char>(character)) != 0) {
      spaced = true;
      continue;
    }
    if (spaced) {
      folded.push_back(' ');
      spaced = false;
    }
    folded.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
  }
  return folded;
}

/// @return Whether @p complexity names one of the ten forms the limit step derives a limit from. A plan whose form
/// is outside that list is refused here, in the round that produced it, instead of after the judge and the
/// specification calls: the prompt already asks for one of these strings (planner.cpp:28-30), so this is the parse
/// enforcing the contract the model was given.
[[nodiscard]] inline auto known_complexity_form(std::string_view complexity) -> bool {
  auto form = std::string{trimmed(complexity)};
  if (form.size() > 2 && form.starts_with("O(") && form.ends_with(')')) {
    form = form.substr(2, form.size() - 3);
  }
  for (const auto& known :
       {"1", "log n", "n", "n log n", "n log^2 n", "n^2", "n^2 log n", "n^3", "n sqrt n", "2^n"}) {
    if (form == known) {
      return true;
    }
  }
  return false;
}

/// @return The set of noun-like words @p text treats as objects, lowercased and de-duplicated.
///
/// Two concepts are the same plan when they choose the same objects, however differently they are phrased:
/// "precompute prefix sums and subtract endpoints" and "cumulative prices at each stall, endpoints
/// subtracted" both take positions as objects and compute running totals over them. Words that only carry
/// grammar — the, a, each, and, to, of, by, with, two — are dropped, so remaining words name the objects.
[[nodiscard]] inline auto object_words(std::string_view text) -> std::vector<std::string> {
  auto words = std::vector<std::string>{};
  auto current = std::string{};
  const auto flush = [&]() {
    if (current.empty()) {
      return;
    }
    const auto stop = current == "the" || current == "a" || current == "an" || current == "each" ||
                      current == "and" || current == "to" || current == "of" || current == "by" ||
                      current == "with" || current == "two" || current == "its" || current == "it" ||
                      current == "at" || current == "in" || current == "on" || current == "be" ||
                      current == "is" || current == "are" || current == "for";
    if (!stop && std::find(words.begin(), words.end(), current) == words.end()) {
      words.push_back(current);
    }
    current.clear();
  };
  for (const auto character : trimmed(text)) {
    const auto ch = static_cast<unsigned char>(character);
    if (std::isalnum(ch) != 0) {
      current.push_back(static_cast<char>(std::tolower(ch)));
    } else {
      flush();
    }
  }
  flush();
  return words;
}

/// @return Whether two concepts take the same objects: their object-word sets overlap in at least half of
/// the smaller set, so one concept written twice in different words is still refused as one plan.
[[nodiscard]] inline auto same_objects(const std::vector<std::string>& left,
                                        const std::vector<std::string>& right) -> bool {
  if (left.empty() || right.empty()) {
    return false;
  }
  auto shared = std::size_t{0};
  for (const auto& word : left) {
    if (std::find(right.begin(), right.end(), word) != right.end()) {
      ++shared;
    }
  }
  const auto smaller = left.size() < right.size() ? left.size() : right.size();
  return shared * 2 >= smaller;
}

}  // namespace cms::generate::detail
