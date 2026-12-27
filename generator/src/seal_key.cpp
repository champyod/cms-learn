#include <cms/generate/seal_key.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cms::generate {
namespace {

constexpr std::size_t MAX_KEY_FILE_BYTES = 4096;
constexpr std::size_t SEAL_KEY_BYTES = 32;

auto trim_ws(std::string_view text) -> std::string_view {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

auto hex_nibble(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<std::uint8_t>(ch - 'a' + 10);
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<std::uint8_t>(ch - 'A' + 10);
  }
  return std::nullopt;
}

auto decode_hex(std::string_view text) -> std::optional<std::string> {
  if (text.size() != SEAL_KEY_BYTES * 2) {
    return std::nullopt;
  }
  auto out = std::string(SEAL_KEY_BYTES, '\0');
  for (std::size_t i = 0; i < SEAL_KEY_BYTES; ++i) {
    const auto hi = hex_nibble(text[i * 2]);
    const auto lo = hex_nibble(text[(i * 2) + 1]);
    if (!hi || !lo) {
      return std::nullopt;
    }
    out[i] = static_cast<char>((static_cast<std::uint32_t>(*hi) << 4U) |
                               static_cast<std::uint32_t>(*lo));
  }
  return out;
}

auto b64_value(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<std::uint8_t>(ch - 'A');
  }
  if (ch >= 'a' && ch <= 'z') {
    return static_cast<std::uint8_t>(ch - 'a' + 26);
  }
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0' + 52);
  }
  if (ch == '+' || ch == '-') {
    return std::uint8_t{62};
  }
  if (ch == '/' || ch == '_') {
    return std::uint8_t{63};
  }
  return std::nullopt;
}

auto decode_base64(std::string_view text) -> std::optional<std::string> {
  while (!text.empty() && text.back() == '=') {
    text.remove_suffix(1);
  }
  if (text.empty() || text.size() % 4 == 1 || text.size() > 128) {
    return std::nullopt;
  }
  auto out = std::string{};
  std::size_t pos = 0;
  while (pos + 4 <= text.size()) {
    auto d = std::array<std::uint32_t, 4>{};
    for (std::size_t i = 0; i < 4; ++i) {
      const auto decoded = b64_value(text[pos + i]);
      if (!decoded) {
        return std::nullopt;
      }
      d[i] = *decoded;
    }
    const std::uint32_t v = (d[0] << 18U) | (d[1] << 12U) | (d[2] << 6U) | d[3];
    out.push_back(static_cast<char>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<char>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<char>(v & 0xFFU));
    pos += 4;
  }
  const std::size_t tail = text.size() - pos;
  if (tail == 2) {
    const auto a = b64_value(text[pos]);
    const auto b = b64_value(text[pos + 1]);
    if (!a || !b || (static_cast<std::uint32_t>(*b) & 0x0FU) != 0U) {
      return std::nullopt;
    }
    out.push_back(static_cast<char>((static_cast<std::uint32_t>(*a) << 2U) |
                                    (static_cast<std::uint32_t>(*b) >> 4U)));
  } else if (tail == 3) {
    const auto a = b64_value(text[pos]);
    const auto b = b64_value(text[pos + 1]);
    const auto c = b64_value(text[pos + 2]);
    if (!a || !b || !c || (static_cast<std::uint32_t>(*c) & 0x03U) != 0U) {
      return std::nullopt;
    }
    const std::uint32_t av = *a;
    const std::uint32_t bv = *b;
    const std::uint32_t cv = *c;
    out.push_back(static_cast<char>((av << 2U) | (bv >> 4U)));
    out.push_back(static_cast<char>(((bv & 0x0FU) << 4U) | (cv >> 2U)));
  }
  return out;
}

auto invalid(std::string_view env_name) -> Error {
  return Error::make(
      ErrorCode::invalid_argument,
      std::string{env_name} + " file must contain 32 raw bytes, 64 hex chars, or base64 of 32 bytes");
}

}  // namespace

auto decode_seal_key_material(std::string_view contents, std::string_view env_name)
    -> Result<std::string> {
  if (contents.size() == SEAL_KEY_BYTES) {
    return std::string{contents};
  }
  const auto trimmed = trim_ws(contents);
  if (auto hex = decode_hex(trimmed); hex.has_value()) {
    return *hex;
  }
  if (auto decoded = decode_base64(trimmed); decoded.has_value() && decoded->size() == SEAL_KEY_BYTES) {
    return *decoded;
  }
  return std::unexpected(invalid(env_name));
}

auto read_seal_key_file(std::string_view path, std::string_view env_name) -> Result<std::string> {
  if (path.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       std::string{env_name} + " names no seal key file"));
  }
  auto in = std::ifstream{std::string{path}, std::ios::binary};
  if (!in) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       std::string{env_name} + " names a seal key file that cannot be opened"));
  }
  auto buffer = std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad() || buffer.empty() || buffer.size() > MAX_KEY_FILE_BYTES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string{env_name} + " file is empty, unreadable, or too large"));
  }
  return decode_seal_key_material(std::string_view{buffer.data(), buffer.size()}, env_name);
}

}  // namespace cms::generate
