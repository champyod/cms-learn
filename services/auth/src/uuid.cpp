#include <cms/auth/uuid.hpp>

#include <array>
#include <ctime>

#include <sodium.h>

namespace cms::auth {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

}  // namespace

auto generate_uuid_v7() -> Result<std::string> {
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  std::int64_t ms = 0;
  struct timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    ms = static_cast<std::int64_t>(ts.tv_sec) * 1000LL +
         static_cast<std::int64_t>(ts.tv_nsec / 1000000L);
  }
  const auto u_ms = static_cast<std::uint64_t>(ms);
  for (std::size_t i = 0; i < 6; ++i) {
    raw[i] = static_cast<std::uint8_t>((u_ms >> (40U - 8U * i)) & 0xFFU);
  }
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x70U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);
  std::string out;
  out.reserve(36);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out.push_back('-');
    }
    out.push_back(HEX_DIGITS[(static_cast<unsigned>(raw[i]) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[raw[i] & 0x0FU]);
  }
  return out;
}

auto is_valid_uuid_text(std::string_view text) noexcept -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') {
        return false;
      }
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                 (ch >= 'A' && ch <= 'F'))) {
      return false;
    }
  }
  return true;
}

auto as_byte_span(std::span<const std::uint8_t> bytes) -> std::span<const std::byte> {
  return {reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()};
}

auto as_u8_span(std::span<const std::byte> bytes) -> std::span<const std::uint8_t> {
  return {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
}

}  // namespace cms::auth
