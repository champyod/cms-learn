#include <cms/auth/base64url.hpp>

#include <array>
#include <optional>
#include <vector>

#include <sodium.h>

namespace cms::auth {
namespace {

constexpr std::string_view ALPHABET =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

auto decode_char(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<std::uint8_t>(ch - 'A');
  }
  if (ch >= 'a' && ch <= 'z') {
    return static_cast<std::uint8_t>(ch - 'a' + 26);
  }
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0' + 52);
  }
  if (ch == '-') {
    return std::uint8_t{62};
  }
  if (ch == '_') {
    return std::uint8_t{63};
  }
  return std::nullopt;
}

}  // namespace

auto encode_b64url(std::span<const std::uint8_t> bytes) -> std::string {
  std::string out;
  out.reserve((bytes.size() * 4 + 2) / 3);
  std::size_t i = 0;
  while (i + 3 <= bytes.size()) {
    const std::uint32_t v = (static_cast<std::uint32_t>(bytes[i]) << 16U) |
                            (static_cast<std::uint32_t>(bytes[i + 1]) << 8U) |
                            static_cast<std::uint32_t>(bytes[i + 2]);
    out.push_back(ALPHABET[(v >> 18U) & 0x3FU]);
    out.push_back(ALPHABET[(v >> 12U) & 0x3FU]);
    out.push_back(ALPHABET[(v >> 6U) & 0x3FU]);
    out.push_back(ALPHABET[v & 0x3FU]);
    i += 3;
  }
  if (i + 1 == bytes.size()) {
    const std::uint32_t v = static_cast<std::uint32_t>(bytes[i]) << 16U;
    out.push_back(ALPHABET[(v >> 18U) & 0x3FU]);
    out.push_back(ALPHABET[(v >> 12U) & 0x3FU]);
  } else if (i + 2 == bytes.size()) {
    const std::uint32_t v = (static_cast<std::uint32_t>(bytes[i]) << 16U) |
                            (static_cast<std::uint32_t>(bytes[i + 1]) << 8U);
    out.push_back(ALPHABET[(v >> 18U) & 0x3FU]);
    out.push_back(ALPHABET[(v >> 12U) & 0x3FU]);
    out.push_back(ALPHABET[(v >> 6U) & 0x3FU]);
  }
  return out;
}

auto decode_b64url(std::string_view text) -> Result<std::vector<std::uint8_t>> {
  while (!text.empty() && text.back() == '=') {
    text.remove_suffix(1);
  }
  if (text.size() % 4 == 1) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid base64url length"));
  }
  const auto full_groups = text.size() / 4;
  const auto tail = text.size() % 4;
  std::vector<std::uint8_t> out;
  out.reserve(full_groups * 3 + (tail == 0 ? 0 : tail - 1));
  for (std::size_t i = 0; i < full_groups; ++i) {
    std::array<std::uint32_t, 4> d{};
    for (std::size_t j = 0; j < 4; ++j) {
      const auto decoded = decode_char(text[i * 4 + j]);
      if (!decoded) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid base64url char"));
      }
      d[j] = *decoded;
    }
    const std::uint32_t v = (d[0] << 18U) | (d[1] << 12U) | (d[2] << 6U) | d[3];
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  }
  if (tail == 2) {
    const auto a = decode_char(text[full_groups * 4]);
    const auto b = decode_char(text[full_groups * 4 + 1]);
    if (!a || !b || (static_cast<std::uint32_t>(*b) & 0x0FU) != 0U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "non-canonical base64url"));
    }
    out.push_back(static_cast<std::uint8_t>((static_cast<std::uint32_t>(*a) << 2U) |
                                            (static_cast<std::uint32_t>(*b) >> 4U)));
  } else if (tail == 3) {
    const auto a = decode_char(text[full_groups * 4]);
    const auto b = decode_char(text[full_groups * 4 + 1]);
    const auto c = decode_char(text[full_groups * 4 + 2]);
    if (!a || !b || !c || (static_cast<std::uint32_t>(*c) & 0x03U) != 0U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "non-canonical base64url"));
    }
    const std::uint32_t av = *a;
    const std::uint32_t bv = *b;
    const std::uint32_t cv = *c;
    out.push_back(static_cast<std::uint8_t>((av << 2U) | (bv >> 4U)));
    out.push_back(static_cast<std::uint8_t>(((bv & 0x0FU) << 4U) | (cv >> 2U)));
  }
  return out;
}

auto random_b64url(std::size_t num_bytes) -> Result<std::string> {
  if (num_bytes == 0 || num_bytes > 4096) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid random token size"));
  }
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::vector<std::uint8_t> raw(num_bytes);
  randombytes_buf(raw.data(), raw.size());
  return encode_b64url(raw);
}

}  // namespace cms::auth
