#include <cms/judge/kafel.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::judge::nsjail {
namespace {

enum class TokenKind : std::uint8_t { identifier, number, open_brace, close_brace, open_paren, close_paren, comma };

struct Token {
  TokenKind kind{TokenKind::identifier};
  std::string text;
};

struct Lexed {
  std::vector<Token> tokens;
  std::vector<std::string> defined;
};

struct Action {
  std::string name;
};

struct ParsedPolicy {
  std::string name;
  std::string default_action;
  std::vector<std::string> allowed;
  std::vector<std::string> denied;
  std::vector<std::string> defined;
};

auto invalid(std::string_view message) -> std::unexpected<Error> {
  return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
}

auto is_deny_action(std::string_view name) noexcept -> bool {
  return name == "ERRNO" || name == "KILL" || name == "KILL_PROCESS" || name == "KILL_THREAD" ||
         name == "DENY";
}

// socketpair and recvfrom are AF_UNIX IPC primitives, never egress without socket or connect.
auto is_network_egress_syscall(std::string_view syscall) noexcept -> bool {
  constexpr std::array<std::string_view, 15> EGRESS{
      "socket",       "bind",       "listen",      "accept",     "accept4",    "connect",
      "sendto",       "sendmsg",    "recvmsg",     "sendmmsg",   "recvmmsg",   "shutdown",
      "getsockname",  "getpeername", "socketcall"};
  for (const auto name : EGRESS) {
    if (name == syscall) {
      return true;
    }
  }
  return false;
}

auto is_identifier_start(char ch) noexcept -> bool {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

auto is_word_char(char ch) noexcept -> bool {
  return is_identifier_start(ch) || (ch >= '0' && ch <= '9');
}

auto take_word_token(std::string_view text, std::size_t& index) -> std::string {
  const auto start = index;
  while (index < text.size() && is_word_char(text[index])) {
    ++index;
  }
  return std::string{text.substr(start, index - start)};
}

auto take_define(std::string_view text, std::size_t& index, std::vector<std::string>& defined)
    -> Result<void> {
  constexpr std::string_view DIRECTIVE = "#define";
  if (!text.substr(index).starts_with(DIRECTIVE)) {
    return invalid("unsupported Kafel directive");
  }
  index += DIRECTIVE.size();
  while (index < text.size() && (text[index] == ' ' || text[index] == '\t')) {
    ++index;
  }
  if (index >= text.size() || !is_identifier_start(text[index])) {
    return invalid("Kafel #define name is missing");
  }
  defined.push_back(take_word_token(text, index));
  while (index < text.size() && (text[index] == ' ' || text[index] == '\t')) {
    ++index;
  }
  const auto digits = index;
  while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
    ++index;
  }
  if (index == digits) {
    return invalid("Kafel #define value is missing");
  }
  return {};
}

auto tokenize(std::string_view text) -> Result<Lexed> {
  Lexed lexed;
  std::size_t index = 0;
  while (index < text.size()) {
    const char ch = text[index];
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
      ++index;
      continue;
    }
    if (ch == '/' && index + 1 < text.size() && text[index + 1] == '/') {
      while (index < text.size() && text[index] != '\n') {
        ++index;
      }
      continue;
    }
    if (ch == '#') {
      auto defined = take_define(text, index, lexed.defined);
      if (!defined.has_value()) {
        return std::unexpected(defined.error());
      }
      continue;
    }
    if (is_identifier_start(ch)) {
      lexed.tokens.push_back(Token{TokenKind::identifier, take_word_token(text, index)});
      continue;
    }
    if (ch >= '0' && ch <= '9') {
      const auto start = index;
      while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
        ++index;
      }
      lexed.tokens.push_back(Token{TokenKind::number, std::string{text.substr(start, index - start)}});
      continue;
    }
    switch (ch) {
      case '{': lexed.tokens.push_back(Token{TokenKind::open_brace, "{"}); break;
      case '}': lexed.tokens.push_back(Token{TokenKind::close_brace, "}"}); break;
      case '(': lexed.tokens.push_back(Token{TokenKind::open_paren, "("}); break;
      case ')': lexed.tokens.push_back(Token{TokenKind::close_paren, ")"}); break;
      case ',': lexed.tokens.push_back(Token{TokenKind::comma, ","}); break;
      default: return invalid("unexpected Kafel character in policy");
    }
    ++index;
  }
  return lexed;
}

class PolicyParser {
 public:
  explicit PolicyParser(const Lexed& lexed) : tokens_{lexed.tokens}, defined_{lexed.defined} {}

  auto parse() -> Result<ParsedPolicy> {
    if (!take_identifier("POLICY")) {
      return invalid("Kafel policy expected POLICY");
    }
    auto name = take_word();
    if (!name.has_value()) {
      return invalid("Kafel policy name is missing");
    }
    if (!take(TokenKind::open_brace)) {
      return invalid("Kafel policy block is missing");
    }
    ParsedPolicy parsed{};
    parsed.name = *name;
    parsed.defined = defined_;
    auto blocks = parse_blocks(parsed);
    if (!blocks.has_value()) {
      return std::unexpected(blocks.error());
    }
    if (!take_identifier("USE") || take_word() != name) {
      return invalid("Kafel USE must reference the declared policy");
    }
    if (!take_identifier("DEFAULT")) {
      return invalid("Kafel policy expected DEFAULT <deny action>");
    }
    auto action = parse_action();
    if (!action.has_value()) {
      return invalid("Kafel DEFAULT needs a deny action");
    }
    if (!is_deny_action(action->name)) {
      return invalid("Kafel DEFAULT action must deny");
    }
    if (index_ != tokens_.size()) {
      return invalid("trailing tokens after Kafel policy");
    }
    parsed.default_action = action->name;
    return parsed;
  }

 private:
  const std::vector<Token>& tokens_;
  const std::vector<std::string>& defined_;
  std::size_t index_{0};

  auto peek() const -> const Token* {
    return index_ < tokens_.size() ? &tokens_[index_] : nullptr;
  }

  auto take(TokenKind kind) -> bool {
    const auto* token = peek();
    if (token == nullptr || token->kind != kind) {
      return false;
    }
    ++index_;
    return true;
  }

  auto take_word() -> std::optional<std::string> {
    const auto* token = peek();
    if (token == nullptr || token->kind != TokenKind::identifier) {
      return std::nullopt;
    }
    ++index_;
    return token->text;
  }

  auto take_identifier(std::string_view word) -> bool {
    const auto* token = peek();
    if (token == nullptr || token->kind != TokenKind::identifier || token->text != word) {
      return false;
    }
    ++index_;
    return true;
  }

  auto parse_action() -> std::optional<Action> {
    auto name = take_word();
    if (!name.has_value()) {
      return std::nullopt;
    }
    if (*name != "ERRNO") {
      return Action{*name};
    }
    if (!take(TokenKind::open_paren) || peek() == nullptr || peek()->kind != TokenKind::number) {
      return std::nullopt;
    }
    ++index_;
    if (!take(TokenKind::close_paren)) {
      return std::nullopt;
    }
    return Action{*name};
  }

  auto parse_blocks(ParsedPolicy& parsed) -> Result<void> {
    auto is_first = true;
    while (!take(TokenKind::close_brace)) {
      if (!is_first && !take(TokenKind::comma)) {
        return invalid("Kafel action blocks are separated by commas");
      }
      is_first = false;
      auto action = parse_action();
      if (!action.has_value()) {
        return invalid("Kafel action block is missing");
      }
      auto* syscalls = &parsed.allowed;
      if (action->name != "ALLOW") {
        if (!is_deny_action(action->name)) {
          return invalid("Kafel action must be ALLOW or a deny action");
        }
        syscalls = &parsed.denied;
      }
      if (!take(TokenKind::open_brace)) {
        return invalid("Kafel action block is missing its syscall list");
      }
      auto count = std::size_t{0};
      while (!take(TokenKind::close_brace)) {
        if (take(TokenKind::comma)) {
          continue;
        }
        auto word = take_word();
        if (!word.has_value()) {
          return invalid("Kafel action block contains a malformed entry");
        }
        syscalls->push_back(*word);
        ++count;
      }
      if (count == 0) {
        return invalid("Kafel action block is empty");
      }
    }
    if (parsed.allowed.empty()) {
      return invalid("Kafel ALLOW block is required");
    }
    return {};
  }
};

auto parse_policy(std::string_view text) -> Result<ParsedPolicy> {
  if (text.empty() || text.size() > MAX_KAFEL_POLICY_BYTES) {
    return invalid("Kafel policy must be 1..65536 bytes");
  }
  auto lexed = tokenize(text);
  if (!lexed.has_value()) {
    return std::unexpected(lexed.error());
  }
  return PolicyParser{*lexed}.parse();
}

}  // namespace

auto validate_kafel_policy(std::string_view text) -> Result<std::string> {
  auto parsed = parse_policy(text);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return parsed->name;
}

auto load_kafel_policy(const std::filesystem::path& directory, std::string_view filename)
    -> Result<KafelPolicy> {
  if (filename.empty() || filename.find('/') != std::string_view::npos ||
      filename.find('\\') != std::string_view::npos || filename == "." || filename == "..") {
    return invalid("Kafel policy file name must be a single file name");
  }
  const auto path = directory / std::string{filename};
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "Kafel policy file cannot be opened: " + path.string()));
  }
  auto text = std::string{};
  auto buffer = std::array<char, 4096>{};
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0) {
      text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    if (text.size() > MAX_KAFEL_POLICY_BYTES) {
      return invalid("Kafel policy exceeds 64 KiB");
    }
  }
  auto parsed = parse_policy(text);
  if (!parsed.has_value()) {
    return invalid(path.string() + ": " + parsed.error().message);
  }
  return KafelPolicy{.name = parsed->name,
                     .filename = std::string{filename},
                     .allowed_syscalls = parsed->allowed,
                     .text = std::move(text)};
}

auto kafel_permits(std::string_view text, std::string_view syscall) -> bool {
  auto parsed = parse_policy(text);
  if (!parsed.has_value()) {
    return false;
  }
  for (const auto& allowed : parsed->allowed) {
    if (allowed == syscall) {
      return true;
    }
  }
  return false;
}

auto kafel_forbids_network(std::string_view text) -> bool {
  auto parsed = parse_policy(text);
  if (!parsed.has_value()) {
    return false;
  }
  for (const auto& allowed : parsed->allowed) {
    if (is_network_egress_syscall(allowed)) {
      return false;
    }
  }
  return true;
}

}  // namespace cms::judge::nsjail
