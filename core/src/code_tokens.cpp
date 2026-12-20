#include <cms/code_tokens.hpp>

#include <array>
#include <cctype>
#include <cstddef>

namespace cms {
namespace {
constexpr std::array<std::string_view, 92> KEYWORDS{{
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case",
    "catch", "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept", "const", "consteval",
    "constexpr", "constinit", "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype",
    "default", "delete", "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern",
    "false", "float", "for", "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace",
    "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq", "private", "protected",
    "public", "register", "reinterpret_cast", "requires", "return", "short", "signed", "sizeof", "static",
    "static_assert", "static_cast", "struct", "switch", "template", "this", "thread_local", "throw",
    "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void",
    "volatile", "wchar_t", "while", "xor", "xor_eq",
}};

constexpr std::array<std::string_view, 21> MULTI_CHAR_PUNCTUATION{{
    "<<=", ">>=", "...", "->*", "<=>", "::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&",
    "||", "+=", "-=", "*=", "/=",
}};

auto is_identifier_start(char value) -> bool {
  return std::isalpha(static_cast<unsigned char>(value)) != 0 || value == '_' || value == '$';
}

auto is_identifier_part(char value) -> bool {
  return is_identifier_start(value) || std::isdigit(static_cast<unsigned char>(value)) != 0;
}

auto is_digit(char value) -> bool { return std::isdigit(static_cast<unsigned char>(value)) != 0; }

/// A raw string is `R"delim( ... )delim"` and ends at the same delimiter, so the scan carries the delimiter.
auto scan_raw_string(std::string_view source, std::size_t start) -> std::size_t {
  const auto quote = source.find('"', start);
  if (quote == std::string_view::npos) {
    return source.size();
  }
  const auto open = source.find('(', quote + 1);
  if (open == std::string_view::npos) {
    return source.size();
  }
  const auto delimiter = source.substr(quote + 1, open - quote - 1);
  const auto closing = ")" + std::string{delimiter} + "\"";
  const auto end = source.find(closing, open + 1);
  return end == std::string_view::npos ? source.size() : end + closing.size();
}

auto scan_quoted(std::string_view source, std::size_t start) -> std::size_t {
  const auto quote = source[start];
  auto index = start + 1;
  while (index < source.size()) {
    if (source[index] == '\\') {
      index += 2;
      continue;
    }
    if (source[index] == quote) {
      return index + 1;
    }
    index++;
  }
  return source.size();
}

auto skip_space_and_comments(std::string_view source, std::size_t start) -> std::size_t {
  auto index = start;
  while (index < source.size()) {
    if (std::isspace(static_cast<unsigned char>(source[index])) != 0) {
      index++;
    } else if (source.compare(index, 2, "//") == 0) {
      const auto line_end = source.find('\n', index);
      index = line_end == std::string_view::npos ? source.size() : line_end + 1;
    } else if (source.compare(index, 2, "/*") == 0) {
      const auto close = source.find("*/", index + 2);
      index = close == std::string_view::npos ? source.size() : close + 2;
    } else {
      break;
    }
  }
  return index;
}

auto scan_number(std::string_view source, std::size_t start) -> std::size_t {
  auto index = start;
  while (index < source.size()) {
    if (is_identifier_part(source[index]) || source[index] == '\'' || source[index] == '.') {
      index++;
    } else {
      break;
    }
  }
  return index;
}

}  // namespace

auto is_cpp_keyword(std::string_view word) noexcept -> bool {
  for (const auto& keyword : KEYWORDS) {
    if (keyword == word) {
      return true;
    }
  }
  return false;
}

auto tokenize_cpp(std::string_view source) -> std::vector<CodeToken> {
  auto tokens = std::vector<CodeToken>{};
  auto index = std::size_t{0};
  while (index < source.size()) {
    index = skip_space_and_comments(source, index);
    if (index >= source.size()) {
      break;
    }
    const auto start = index;
    const auto value = source[index];
    if (is_identifier_start(value) && value == 'R' && index + 1 < source.size() && source[index + 1] == '"') {
      index = scan_raw_string(source, start);
      tokens.push_back({CodeTokenKind::string_literal, std::string{source.substr(start, index - start)}});
      continue;
    }
    if (is_identifier_start(value)) {
      index = scan_number(source, start);
      const auto text = std::string{source.substr(start, index - start)};
      tokens.push_back({is_cpp_keyword(text) ? CodeTokenKind::keyword : CodeTokenKind::identifier, text});
      continue;
    }
    if (is_digit(value) || (value == '.' && index + 1 < source.size() && is_digit(source[index + 1]))) {
      index = scan_number(source, start);
      tokens.push_back({CodeTokenKind::number, std::string{source.substr(start, index - start)}});
      continue;
    }
    if (value == '"') {
      index = scan_quoted(source, start);
      tokens.push_back({CodeTokenKind::string_literal, std::string{source.substr(start, index - start)}});
      continue;
    }
    if (value == '\'') {
      index = scan_quoted(source, start);
      tokens.push_back({CodeTokenKind::char_literal, std::string{source.substr(start, index - start)}});
      continue;
    }
    auto matched = false;
    for (const auto& candidate : MULTI_CHAR_PUNCTUATION) {
      if (source.compare(index, candidate.size(), candidate) == 0) {
        tokens.push_back({CodeTokenKind::punctuation, std::string{candidate}});
        index += candidate.size();
        matched = true;
        break;
      }
    }
    if (!matched) {
      tokens.push_back({CodeTokenKind::punctuation, std::string{value}});
      index++;
    }
  }
  return tokens;
}

}  // namespace cms
