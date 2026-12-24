#include "time_util.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string_view>

namespace cms::control {
namespace {

constexpr std::int64_t NANOS_PER_SECOND = 1000000000LL;
constexpr std::int64_t MICROS_PER_SECOND = 1000000LL;

[[nodiscard]] auto parse_fixed_digits(std::string_view text, std::size_t start, std::size_t count)
    -> Result<std::int64_t> {
  if (start + count > text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "truncated timestamp field from database"));
  }
  std::int64_t value = 0;
  for (std::size_t i = start; i < start + count; ++i) {
    const char ch = text[i];
    if (ch < '0' || ch > '9') {
      return std::unexpected(
          Error::make(ErrorCode::internal, "non-numeric timestamp field from database"));
    }
    value = value * 10 + (ch - '0');
  }
  return value;
}

[[nodiscard]] auto parse_fractional_nanos(std::string_view fraction) -> Result<std::int64_t> {
  if (fraction.empty() || fraction.size() > 9) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid fractional seconds in database timestamp"));
  }
  std::int64_t nanos = 0;
  for (const char ch : fraction) {
    if (ch < '0' || ch > '9') {
      return std::unexpected(
          Error::make(ErrorCode::internal, "invalid fractional seconds in database timestamp"));
    }
    nanos = nanos * 10 + (ch - '0');
  }
  for (std::size_t i = fraction.size(); i < 9; ++i) {
    nanos *= 10;
  }
  return nanos;
}

[[nodiscard]] auto parse_offset_seconds(std::string_view offset) -> Result<std::int64_t> {
  if (offset.empty() || offset == "Z" || offset == "z") {
    return 0;
  }
  if (offset.front() != '+' && offset.front() != '-') {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid timezone offset in database timestamp"));
  }
  const std::int64_t sign = offset.front() == '-' ? -1 : 1;
  const std::string_view rest = offset.substr(1);
  const std::size_t colon = rest.find(':');
  const std::string_view hour_text = colon == std::string_view::npos ? rest : rest.substr(0, colon);
  const std::string_view minute_text =
      colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
  if (hour_text.empty() || hour_text.size() > 2 || minute_text.size() > 2) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid timezone offset in database timestamp"));
  }
  std::int64_t hours = 0;
  auto [hptr, hec] = std::from_chars(hour_text.data(), hour_text.data() + hour_text.size(), hours);
  if (hec != std::errc{} || hptr != hour_text.data() + hour_text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "invalid timezone offset in database timestamp"));
  }
  std::int64_t minutes = 0;
  if (!minute_text.empty()) {
    auto [mptr, mec] =
        std::from_chars(minute_text.data(), minute_text.data() + minute_text.size(), minutes);
    if (mec != std::errc{} || mptr != minute_text.data() + minute_text.size()) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "invalid timezone offset in database timestamp"));
    }
  }
  return sign * ((hours * 3600) + (minutes * 60));
}

}  // namespace

auto unix_micros_to_timestamp(std::int64_t unix_micros) -> google::protobuf::Timestamp {
  google::protobuf::Timestamp timestamp;
  std::int64_t seconds = unix_micros / MICROS_PER_SECOND;
  std::int64_t micros = unix_micros % MICROS_PER_SECOND;
  if (micros < 0) {
    micros += MICROS_PER_SECOND;
    seconds -= 1;
  }
  timestamp.set_seconds(seconds);
  timestamp.set_nanos(static_cast<std::int32_t>(micros * 1000));
  return timestamp;
}

auto now_timestamp() -> google::protobuf::Timestamp {
  const auto now = std::chrono::system_clock::now();
  const auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
  return unix_micros_to_timestamp(static_cast<std::int64_t>(micros));
}

auto timestamp_to_unix_micros(const google::protobuf::Timestamp& timestamp)
    -> Result<std::int64_t> {
  if (timestamp.nanos() < 0 || timestamp.nanos() >= NANOS_PER_SECOND) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "timestamp nanos out of range"));
  }
  if (timestamp.seconds() > (std::numeric_limits<std::int64_t>::max() / MICROS_PER_SECOND) - 1 ||
      timestamp.seconds() < (std::numeric_limits<std::int64_t>::min() / MICROS_PER_SECOND) + 1) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "timestamp seconds out of range"));
  }
  return timestamp.seconds() * MICROS_PER_SECOND + (timestamp.nanos() / 1000);
}

auto parse_postgres_timestamptz(std::string_view text) -> Result<google::protobuf::Timestamp> {
  if (text.size() < 19) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "database timestamp is too short"));
  }
  if (text[4] != '-' || text[7] != '-' || (text[10] != ' ' && text[10] != 'T') ||
      text[13] != ':' || text[16] != ':') {
    return std::unexpected(
        Error::make(ErrorCode::internal, "database timestamp has an unexpected format"));
  }
  auto year = parse_fixed_digits(text, 0, 4);
  auto month = parse_fixed_digits(text, 5, 2);
  auto day = parse_fixed_digits(text, 8, 2);
  auto hour = parse_fixed_digits(text, 11, 2);
  auto minute = parse_fixed_digits(text, 14, 2);
  auto second = parse_fixed_digits(text, 17, 2);
  if (!year || !month || !day || !hour || !minute || !second) {
    return std::unexpected(Error::make(ErrorCode::internal, "database timestamp fields invalid"));
  }
  std::size_t cursor = 19;
  std::int64_t nanos = 0;
  if (cursor < text.size() && text[cursor] == '.') {
    ++cursor;
    const std::size_t fraction_start = cursor;
    while (cursor < text.size() && text[cursor] >= '0' && text[cursor] <= '9') {
      ++cursor;
    }
    auto parsed_nanos = parse_fractional_nanos(text.substr(fraction_start, cursor - fraction_start));
    if (!parsed_nanos.has_value()) {
      return std::unexpected(parsed_nanos.error());
    }
    nanos = *parsed_nanos;
  }
  auto offset = parse_offset_seconds(text.substr(cursor));
  if (!offset.has_value()) {
    return std::unexpected(offset.error());
  }
  if (*month < 1 || *month > 12 || *day < 1 || *day > 31 || *hour > 23 || *minute > 59 ||
      *second > 60) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "database timestamp field out of range"));
  }
  const std::chrono::year_month_day ymd{std::chrono::year{static_cast<int>(*year)},
                                        std::chrono::month{static_cast<unsigned>(*month)},
                                        std::chrono::day{static_cast<unsigned>(*day)}};
  if (!ymd.ok()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "database timestamp date is not a valid calendar day"));
  }
  const auto days = std::chrono::sys_days{ymd};
  const auto whole = days + std::chrono::hours{*hour} + std::chrono::minutes{*minute} +
                     std::chrono::seconds{*second} - std::chrono::seconds{*offset};
  google::protobuf::Timestamp timestamp;
  timestamp.set_seconds(static_cast<std::int64_t>(whole.time_since_epoch().count()));
  timestamp.set_nanos(static_cast<std::int32_t>(nanos));
  return timestamp;
}

}  // namespace cms::control
