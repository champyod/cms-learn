#include <catch2/catch_test_macros.hpp>

#include <string>

#include "cms/code_tokens.hpp"

namespace {

auto texts(const std::vector<cms::CodeToken>& tokens) -> std::vector<std::string> {
  auto out = std::vector<std::string>{};
  for (const auto& token : tokens) {
    out.push_back(token.text);
  }
  return out;
}

auto first_of_kind(const std::vector<cms::CodeToken>& tokens, cms::CodeTokenKind kind) -> std::string {
  for (const auto& token : tokens) {
    if (token.kind == kind) {
      return token.text;
    }
  }
  return {};
}

}  // namespace

TEST_CASE("a tokenizer drops comments and spacing, and keeps the words", "[code_tokens]") {
  const auto tokens = cms::tokenize_cpp("int  n = 1; // a note\n/* block */ return n;");
  REQUIRE(texts(tokens) == std::vector<std::string>{"int", "n", "=", "1", ";", "return", "n", ";"});
  REQUIRE(tokens[0].kind == cms::CodeTokenKind::keyword);
  REQUIRE(tokens[1].kind == cms::CodeTokenKind::identifier);
  REQUIRE(tokens[3].kind == cms::CodeTokenKind::number);
}

TEST_CASE("a name is a keyword only when it is spelled as one", "[code_tokens]") {
  REQUIRE(cms::is_cpp_keyword("return"));
  REQUIRE(cms::is_cpp_keyword("concept"));
  REQUIRE(cms::is_cpp_keyword("xor_eq"));
  REQUIRE_FALSE(cms::is_cpp_keyword("Return"));
  REQUIRE_FALSE(cms::is_cpp_keyword("returns"));
  REQUIRE_FALSE(cms::is_cpp_keyword(""));
}

TEST_CASE("a number keeps its separators and suffix, and a literal keeps its text", "[code_tokens]") {
  const auto tokens = cms::tokenize_cpp("auto v = 1'000'000ull; auto s = \"a\\\"b\"; auto c = '\\n';");
  REQUIRE(first_of_kind(tokens, cms::CodeTokenKind::number) == "1'000'000ull");
  REQUIRE(first_of_kind(tokens, cms::CodeTokenKind::string_literal) == "\"a\\\"b\"");
  REQUIRE(first_of_kind(tokens, cms::CodeTokenKind::char_literal) == "'\\n'");
}

TEST_CASE("a raw string is one token, whatever its delimiter and content", "[code_tokens]") {
  const auto tokens = cms::tokenize_cpp("auto r = R\"tag( )\" not the end )tag\"; done;");
  auto literals = std::vector<std::string>{};
  for (const auto& token : tokens) {
    if (token.kind == cms::CodeTokenKind::string_literal) {
      literals.push_back(token.text);
    }
  }
  REQUIRE(literals.size() == 1);
  REQUIRE(literals[0] == "R\"tag( )\" not the end )tag\"");
  REQUIRE(tokens.back().text == ";");
}

TEST_CASE("multi-character punctuation is one token, and an unknown byte is still a token", "[code_tokens]") {
  const auto tokens = cms::tokenize_cpp("a->b::c >>= 1; #x");
  const auto words = texts(tokens);
  REQUIRE(words[1] == "->");
  REQUIRE(words[3] == "::");
  REQUIRE(tokens.back().text == "x");
  REQUIRE(tokens.back().kind == cms::CodeTokenKind::identifier);
}
