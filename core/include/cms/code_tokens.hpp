#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cms {

/// @brief What one token is, without asking what it means (ADR 0069).
///
/// The enumeration stops at the level a comparison needs: an identifier is a name, a keyword is one of the
/// C++ keywords, and everything else is the text the source carried. No syntax tree is built, so the reader
/// has no dialect ceiling and fails only on bytes that are not C++ at all.
enum class CodeTokenKind : std::uint8_t {
  identifier,
  keyword,
  number,
  string_literal,
  char_literal,
  punctuation,
};

/// @brief One token: its kind and the exact text the source carried.
struct CodeToken {
  CodeTokenKind kind;
  std::string text;

  friend bool operator==(const CodeToken&, const CodeToken&) = default;
};

/// @brief Turns C++ source text into tokens, dropping whitespace and comments.
/// @param source The stored submission text, of any of the standards the judge accepts.
/// @return Every token in order; a character that starts no token becomes a one-character punctuation token.
[[nodiscard]] auto tokenize_cpp(std::string_view source) -> std::vector<CodeToken>;

/// @brief Whether a name is one of the C++ keywords, so a comparison treats it as fixed text.
[[nodiscard]] auto is_cpp_keyword(std::string_view word) noexcept -> bool;

}  // namespace cms
