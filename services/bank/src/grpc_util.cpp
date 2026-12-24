#include "grpc_util.hpp"

#include <array>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/v1/bank.pb.h>
#include <cms/v1/common.pb.h>

#include <cms/bank/task_manifest.hpp>

namespace cms::bank::grpc_util {
namespace {

struct EnumLanguageEntry {
  cms::v1::LanguageId id;
  std::string_view token;
};

constexpr std::array<EnumLanguageEntry, 10> ENUM_LANGUAGES{{
    {cms::v1::LANGUAGE_ID_C17, "c17"},
    {cms::v1::LANGUAGE_ID_CPP11, "cpp11"},
    {cms::v1::LANGUAGE_ID_CPP14, "cpp14"},
    {cms::v1::LANGUAGE_ID_CPP17, "cpp17"},
    {cms::v1::LANGUAGE_ID_CPP20, "cpp20"},
    {cms::v1::LANGUAGE_ID_CPP23, "cpp23"},
    {cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON, "python3_cpython"},
    {cms::v1::LANGUAGE_ID_PYTHON3_PYPY, "python3_pypy"},
    {cms::v1::LANGUAGE_ID_JAVA_LTS, "java_lts"},
    {cms::v1::LANGUAGE_ID_RUST, "rust"},
}};

auto parse_int(std::string_view text, int digits) noexcept -> std::int32_t {
  if (text.size() < static_cast<std::size_t>(digits)) {
    return -1;
  }
  std::int32_t value = 0;
  for (int i = 0; i < digits; ++i) {
    const char ch = text[static_cast<std::size_t>(i)];
    if (ch < '0' || ch > '9') {
      return -1;
    }
    value = value * 10 + (ch - '0');
  }
  return value;
}

auto days_from_civil(std::int32_t year, std::int32_t month, std::int32_t day) noexcept
    -> std::int64_t {
  const std::int32_t adjusted_year = year - (month <= 2 ? 1 : 0);
  const std::int32_t era = (adjusted_year >= 0 ? adjusted_year : adjusted_year - 399) / 400;
  const std::uint32_t yoe = static_cast<std::uint32_t>(adjusted_year - era * 400);
  const std::uint32_t doy =
      static_cast<std::uint32_t>((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
  const std::uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

auto parse_clock(std::string_view text, std::int64_t& seconds_of_day, std::int64_t& nanos) -> bool {
  if (text.size() < 8U) {
    return false;
  }
  const auto hour = parse_int(text.substr(5, 2), 2);
  const auto minute = parse_int(text.substr(8, 2), 2);
  const auto second = parse_int(text.substr(11, 2), 2);
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) {
    return false;
  }
  seconds_of_day = static_cast<std::int64_t>(hour) * 3600 + minute * 60 + second;
  nanos = 0;
  std::size_t pos = 14;
  if (pos < text.size() && text[pos] == '.') {
    ++pos;
    std::int64_t scale = 100'000'000;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
      if (scale > 0) {
        nanos += static_cast<std::int64_t>(text[pos] - '0') * scale;
        scale /= 10;
      }
      ++pos;
    }
  }
  while (pos < text.size() && text[pos] == ' ') {
    ++pos;
  }
  if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
    const bool negative = text[pos] == '-';
    ++pos;
    const std::string_view rest = text.substr(pos);
    std::int32_t offset_hours = 0;
    std::int32_t offset_minutes = 0;
    if (auto colon = rest.find(':'); colon != std::string_view::npos) {
      offset_hours = parse_int(rest.substr(0, colon), static_cast<int>(rest.substr(0, colon).size()));
      offset_minutes =
          parse_int(rest.substr(colon + 1), static_cast<int>(rest.substr(colon + 1).size()));
    } else if (rest.size() == 4U) {
      offset_hours = parse_int(rest.substr(0, 2), 2);
      offset_minutes = parse_int(rest.substr(2, 2), 2);
    } else {
      offset_hours = parse_int(rest, static_cast<int>(rest.size()));
    }
    if (offset_hours < 0 || offset_minutes < 0) {
      return false;
    }
    const std::int64_t offset_seconds =
        (static_cast<std::int64_t>(offset_hours) * 3600 + offset_minutes * 60) * (negative ? -1 : 1);
    seconds_of_day -= offset_seconds;
  }
  return true;
}

}  // namespace

auto actor_from_call(const rpc::VerifiedCall& call) -> Result<authz::ActorContext> {
  authz::ActorContext actor;
  actor.principal_id = call.claims.sub;
  auto kind = authz::parse_actor_kind(call.claims.actor_kind);
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  actor.kind = *kind;
  if (actor.kind == authz::ActorKind::service) {
    actor.service_name = call.caller_service;
  }
  for (const auto& cap_name : call.claims.caps) {
    auto cap = authz::parse_capability(cap_name);
    if (!cap.has_value()) {
      return std::unexpected(cap.error());
    }
    actor.effective_caps.grant(*cap);
  }
  return actor;
}

auto timestamp_from_us(std::int64_t epoch_us) -> google::protobuf::Timestamp {
  google::protobuf::Timestamp timestamp;
  std::int64_t seconds = epoch_us / 1'000'000;
  std::int64_t micros = epoch_us % 1'000'000;
  if (micros < 0) {
    micros += 1'000'000;
    seconds -= 1;
  }
  timestamp.set_seconds(seconds);
  timestamp.set_nanos(static_cast<std::int32_t>(micros * 1000));
  return timestamp;
}

auto timestamp_from_pg_text(std::string_view text) -> Result<google::protobuf::Timestamp> {
  if (text.size() < 19U) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed database timestamp"));
  }
  const auto year = parse_int(text.substr(0, 4), 4);
  const auto month = parse_int(text.substr(5, 2), 2);
  const auto day = parse_int(text.substr(8, 2), 2);
  if (year < 0 || month < 1 || month > 12 || day < 1 || day > 31 || text[4] != '-' ||
      text[7] != '-' || text[10] != ' ' || text[13] != ':' || text[16] != ':') {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed database timestamp"));
  }
  std::int64_t seconds_of_day = 0;
  std::int64_t nanos = 0;
  if (!parse_clock(text, seconds_of_day, nanos)) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed database timestamp clock"));
  }
  const std::int64_t days = days_from_civil(year, month, day);
  google::protobuf::Timestamp timestamp;
  timestamp.set_seconds(days * 86400 + seconds_of_day);
  timestamp.set_nanos(static_cast<std::int32_t>(nanos));
  return timestamp;
}

auto microseconds_from_timestamp(const google::protobuf::Timestamp& timestamp)
    -> Result<std::int64_t> {
  if (timestamp.nanos() < 0 || timestamp.nanos() > 999'999'999) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "timestamp nanos out of range"));
  }
  return timestamp.seconds() * 1'000'000 + timestamp.nanos() / 1000;
}

auto parse_page_offset(std::string_view token) -> Result<std::int64_t> {
  if (token.empty()) {
    return 0;
  }
  constexpr std::string_view prefix = "off:";
  if (token.starts_with(prefix)) {
    token.remove_prefix(prefix.size());
  }
  std::int64_t offset = 0;
  const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), offset);
  if (token.empty() || ec != std::errc{} || ptr != token.data() + token.size() || offset < 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed page_token"));
  }
  return offset;
}

auto parse_task_kind(cms::v1::TaskKind kind) -> Result<std::string> {
  switch (kind) {
    case cms::v1::TASK_KIND_BATCH:
      return std::string{"batch"};
    case cms::v1::TASK_KIND_INTERACTIVE:
      return std::string{"interactive"};
    case cms::v1::TASK_KIND_GRADER_LINKED:
      return std::string{"grader_linked"};
    case cms::v1::TASK_KIND_OUTPUT_ONLY:
      return std::string{"output_only"};
    case cms::v1::TASK_KIND_UNSPECIFIED:
    default:
      return std::string{"batch"};
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid task_kind"));
}

auto parse_checker_kind(cms::v1::CheckerKind kind) -> Result<std::string> {
  switch (kind) {
    case cms::v1::CHECKER_KIND_STANDARD:
      return std::string{"standard"};
    case cms::v1::CHECKER_KIND_TOKEN:
      return std::string{"token"};
    case cms::v1::CHECKER_KIND_TESTLIB:
      return std::string{"testlib"};
    case cms::v1::CHECKER_KIND_INTERACTIVE:
      return std::string{"interactive"};
    case cms::v1::CHECKER_KIND_UNSPECIFIED:
    default:
      return std::string{"token"};
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid checker_kind"));
}

auto parse_origin(cms::v1::TaskOrigin origin) -> Result<std::string> {
  switch (origin) {
    case cms::v1::TASK_ORIGIN_ORIGINAL:
      return std::string{"original"};
    case cms::v1::TASK_ORIGIN_IMPORTED:
      return std::string{"imported"};
    case cms::v1::TASK_ORIGIN_AI:
      return std::string{"ai"};
    case cms::v1::TASK_ORIGIN_UNSPECIFIED:
    default:
      return std::string{"original"};
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid origin"));
}

auto parse_language_id(cms::v1::LanguageId language) -> Result<std::string> {
  for (const auto& entry : ENUM_LANGUAGES) {
    if (entry.id == language) {
      return std::string{entry.token};
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid language"));
}

auto to_language_id(std::string_view language) -> cms::v1::LanguageId {
  const auto token = canonical_language_token(language);
  if (token.empty()) {
    return cms::v1::LANGUAGE_ID_UNSPECIFIED;
  }
  for (const auto& entry : ENUM_LANGUAGES) {
    if (entry.token == token) {
      return entry.id;
    }
  }
  return cms::v1::LANGUAGE_ID_UNSPECIFIED;
}

}  // namespace cms::bank::grpc_util
