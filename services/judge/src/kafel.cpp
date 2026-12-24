#include <cms/judge/kafel.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::judge::nsjail {
namespace {

struct Token {
  enum class Kind : std::uint8_t { identifier, open_brace, close_brace, comma };
  Kind kind{Kind::identifier};
  std::string text;
};

auto tokenize(std::string_view text) -> Result<std::vector<Token>> {
  auto tokens = std::vector<Token>{};
  std::size_t index = 0;
  while (index < text.size()) {
    const char ch = text[index];
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
      ++index;
      continue;
    }
    if (ch == '#' || (ch == '/' && index + 1 < text.size() && text[index + 1] == '/')) {
      while (index < text.size() && text[index] != '\n') {
        ++index;
      }
      continue;
    }
    if (ch == '{') {
      tokens.push_back(Token{Token::Kind::open_brace, "{"});
      ++index;
      continue;
    }
    if (ch == '}') {
      tokens.push_back(Token{Token::Kind::close_brace, "}"});
      ++index;
      continue;
    }
    if (ch == ',') {
      tokens.push_back(Token{Token::Kind::comma, ","});
      ++index;
      continue;
    }
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_') {
      const auto start = index;
      while (index < text.size()) {
        const char current = text[index];
        const auto is_word = (current >= 'a' && current <= 'z') ||
                             (current >= 'A' && current <= 'Z') ||
                             (current >= '0' && current <= '9') || current == '_';
        if (!is_word) {
          break;
        }
        ++index;
      }
      tokens.push_back(Token{Token::Kind::identifier, std::string{text.substr(start, index - start)}});
      continue;
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "unexpected Kafel character in policy"));
  }
  return tokens;
}

auto is_network_syscall(std::string_view syscall) noexcept -> bool {
  constexpr std::array<std::string_view, 17> NETWORK_SYSCALLS{
      "socket",    "socketpair", "bind",    "listen",  "accept",   "accept4",
      "connect",   "sendto",     "recvfrom", "sendmsg", "recvmsg", "sendmmsg",
      "recvmmsg",  "shutdown",   "getsockname", "getpeername", "socketcall"};
  for (const auto name : NETWORK_SYSCALLS) {
    if (name == syscall) {
      return true;
    }
  }
  return false;
}

}  // namespace

auto validate_kafel_policy(std::string_view text) -> Result<std::string> {
  if (text.empty() || text.size() > MAX_KAFEL_POLICY_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "Kafel policy must be 1..65536 bytes"));
  }
  auto tokens = tokenize(text);
  if (!tokens.has_value()) {
    return std::unexpected(tokens.error());
  }
  const auto& list = *tokens;
  std::size_t index = 0;
  auto expect_identifier = [&list, &index](std::string_view expected) -> Result<void> {
    if (index >= list.size() || list[index].kind != Token::Kind::identifier ||
        list[index].text != expected) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "Kafel policy expected " + std::string{expected}));
    }
    ++index;
    return {};
  };
  if (auto ok = expect_identifier("POLICY"); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if (index >= list.size() || list[index].kind != Token::Kind::identifier) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "Kafel policy name is missing"));
  }
  auto name = list[index++].text;
  if (index >= list.size() || list[index].kind != Token::Kind::open_brace) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "Kafel policy block is missing"));
  }
  ++index;
  if (auto ok = expect_identifier("ALLOW"); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if (index >= list.size() || list[index].kind != Token::Kind::open_brace) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Kafel ALLOW block is missing"));
  }
  ++index;
  auto allowed = std::vector<std::string>{};
  while (index < list.size() && list[index].kind != Token::Kind::close_brace) {
    if (list[index].kind == Token::Kind::comma) {
      ++index;
      continue;
    }
    if (list[index].kind != Token::Kind::identifier) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "Kafel ALLOW block contains a malformed entry"));
    }
    allowed.push_back(list[index++].text);
  }
  if (index >= list.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "Kafel ALLOW block is unterminated"));
  }
  ++index;
  if (index >= list.size() || list[index].kind != Token::Kind::close_brace) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "Kafel policy block is unterminated"));
  }
  ++index;
  if (allowed.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "Kafel ALLOW block is empty"));
  }
  if (auto ok = expect_identifier("USE"); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if (index >= list.size() || list[index].kind != Token::Kind::identifier ||
      list[index].text != name) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Kafel USE must reference the declared policy"));
  }
  ++index;
  if (auto ok = expect_identifier("DEFAULT"); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if (index != list.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "trailing tokens after Kafel policy"));
  }
  return name;
}

auto load_kafel_policy(const std::filesystem::path& directory, std::string_view filename)
    -> Result<KafelPolicy> {
  if (filename.empty() || filename.find('/') != std::string_view::npos ||
      filename.find('\\') != std::string_view::npos || filename == "." || filename == "..") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "Kafel policy file name must be a single file name"));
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
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "Kafel policy exceeds 64 KiB"));
    }
  }
  auto name = validate_kafel_policy(text);
  if (!name.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       path.string() + ": " + name.error().message));
  }
  auto tokens = tokenize(text);
  auto policy = KafelPolicy{.name = *name, .filename = std::string{filename}, .allowed_syscalls = {}, .text = text};
  if (tokens.has_value()) {
    auto in_allow = false;
    for (const auto& token : *tokens) {
      if (token.kind == Token::Kind::identifier && token.text == "ALLOW") {
        in_allow = true;
        continue;
      }
      if (in_allow && token.kind == Token::Kind::identifier && token.text != "USE") {
        policy.allowed_syscalls.push_back(token.text);
      }
      if (in_allow && token.kind == Token::Kind::close_brace) {
        break;
      }
    }
  }
  return policy;
}

auto kafel_permits(std::string_view text, std::string_view syscall) -> bool {
  auto tokens = tokenize(text);
  if (!tokens.has_value()) {
    return false;
  }
  auto inside_allow = false;
  auto depth = 0;
  for (const auto& token : *tokens) {
    if (token.kind == Token::Kind::identifier && token.text == "ALLOW") {
      inside_allow = true;
      continue;
    }
    if (!inside_allow) {
      continue;
    }
    if (token.kind == Token::Kind::open_brace) {
      ++depth;
    } else if (token.kind == Token::Kind::close_brace) {
      if (depth == 0) {
        break;
      }
      --depth;
    } else if (token.kind == Token::Kind::identifier && token.text == syscall) {
      return true;
    }
  }
  return false;
}

auto kafel_forbids_network(std::string_view text) -> bool {
  auto tokens = tokenize(text);
  if (!tokens.has_value()) {
    return false;
  }
  auto inside_allow = false;
  for (const auto& token : *tokens) {
    if (token.kind == Token::Kind::identifier && token.text == "ALLOW") {
      inside_allow = true;
      continue;
    }
    if (!inside_allow) {
      continue;
    }
    if (token.kind == Token::Kind::close_brace) {
      break;
    }
    if (token.kind == Token::Kind::identifier && is_network_syscall(token.text)) {
      return false;
    }
  }
  return true;
}

}  // namespace cms::judge::nsjail
