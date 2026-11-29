#pragma once

#include <cctype>
#include <string>
#include <string_view>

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

/// @return @p prompt carrying the reason the previous answer was refused, so the next ask states the same contract
/// plus what broke. A retry that re-sends the identical prompt is a second guess, not a repair.
[[nodiscard]] inline auto with_refusal(std::string_view prompt, std::string_view refusal) -> std::string {
  return std::string{prompt} + "\n\nYour previous answer was refused: " + std::string{refusal} +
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

}  // namespace cms::generate::detail
