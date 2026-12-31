#pragma once

#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

#include <google/protobuf/timestamp.pb.h>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>
#include <cms/submission/scoring.hpp>
#include <cms/v1/common.pb.h>
#include <cms/v1/submission.pb.h>

namespace cms::submission {

inline auto to_wire_task_kind(cms::v1::TaskKind kind) -> Result<cms::judge::wire::TaskKind> {
  switch (kind) {
    case cms::v1::TASK_KIND_BATCH:
      return cms::judge::wire::TaskKind::batch;
    case cms::v1::TASK_KIND_INTERACTIVE:
      return cms::judge::wire::TaskKind::interactive;
    case cms::v1::TASK_KIND_GRADER_LINKED:
      return cms::judge::wire::TaskKind::grader_linked;
    case cms::v1::TASK_KIND_OUTPUT_ONLY:
      return cms::judge::wire::TaskKind::output_only;
    default:
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_kind is unspecified"));
  }
}

inline auto to_wire_checker_kind(cms::v1::CheckerKind kind)
    -> Result<cms::judge::wire::CheckerKind> {
  switch (kind) {
    case cms::v1::CHECKER_KIND_STANDARD:
      return cms::judge::wire::CheckerKind::standard;
    case cms::v1::CHECKER_KIND_TOKEN:
      return cms::judge::wire::CheckerKind::token;
    case cms::v1::CHECKER_KIND_TESTLIB:
      return cms::judge::wire::CheckerKind::testlib;
    case cms::v1::CHECKER_KIND_INTERACTIVE:
      return cms::judge::wire::CheckerKind::interactive;
    default:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "checker_kind is unspecified"));
  }
}

inline auto to_wire_language(cms::v1::LanguageId language)
    -> Result<cms::judge::wire::LanguageId> {
  switch (language) {
    case cms::v1::LANGUAGE_ID_C17:
      return cms::judge::wire::LanguageId::c17;
    case cms::v1::LANGUAGE_ID_CPP11:
      return cms::judge::wire::LanguageId::cpp11;
    case cms::v1::LANGUAGE_ID_CPP14:
      return cms::judge::wire::LanguageId::cpp14;
    case cms::v1::LANGUAGE_ID_CPP17:
      return cms::judge::wire::LanguageId::cpp17;
    case cms::v1::LANGUAGE_ID_CPP20:
      return cms::judge::wire::LanguageId::cpp20;
    case cms::v1::LANGUAGE_ID_CPP23:
      return cms::judge::wire::LanguageId::cpp23;
    case cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON:
      return cms::judge::wire::LanguageId::python3_cpython;
    case cms::v1::LANGUAGE_ID_PYTHON3_PYPY:
      return cms::judge::wire::LanguageId::python3_pypy;
    case cms::v1::LANGUAGE_ID_JAVA_LTS:
      return cms::judge::wire::LanguageId::java_lts;
    case cms::v1::LANGUAGE_ID_RUST:
      return cms::judge::wire::LanguageId::rust;
    default:
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "language is unspecified"));
  }
}

inline auto to_proto_language(cms::judge::wire::LanguageId language) noexcept -> cms::v1::LanguageId {
  switch (language) {
    case cms::judge::wire::LanguageId::c17:
      return cms::v1::LANGUAGE_ID_C17;
    case cms::judge::wire::LanguageId::cpp11:
      return cms::v1::LANGUAGE_ID_CPP11;
    case cms::judge::wire::LanguageId::cpp14:
      return cms::v1::LANGUAGE_ID_CPP14;
    case cms::judge::wire::LanguageId::cpp17:
      return cms::v1::LANGUAGE_ID_CPP17;
    case cms::judge::wire::LanguageId::cpp20:
      return cms::v1::LANGUAGE_ID_CPP20;
    case cms::judge::wire::LanguageId::cpp23:
      return cms::v1::LANGUAGE_ID_CPP23;
    case cms::judge::wire::LanguageId::python3_cpython:
      return cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON;
    case cms::judge::wire::LanguageId::python3_pypy:
      return cms::v1::LANGUAGE_ID_PYTHON3_PYPY;
    case cms::judge::wire::LanguageId::java_lts:
      return cms::v1::LANGUAGE_ID_JAVA_LTS;
    case cms::judge::wire::LanguageId::rust:
      return cms::v1::LANGUAGE_ID_RUST;
    case cms::judge::wire::LanguageId::unspecified:
      return cms::v1::LANGUAGE_ID_UNSPECIFIED;
  }
  return cms::v1::LANGUAGE_ID_UNSPECIFIED;
}

inline auto to_proto_verdict(cms::judge::wire::Verdict verdict) noexcept -> cms::v1::Verdict {
  switch (verdict) {
    case cms::judge::wire::Verdict::ok:
      return cms::v1::VERDICT_OK;
    case cms::judge::wire::Verdict::wrong_answer:
      return cms::v1::VERDICT_WRONG_ANSWER;
    case cms::judge::wire::Verdict::wrong_format:
      return cms::v1::VERDICT_WRONG_FORMAT;
    case cms::judge::wire::Verdict::partially_correct:
      return cms::v1::VERDICT_PARTIALLY_CORRECT;
    case cms::judge::wire::Verdict::time_limit_exceeded:
      return cms::v1::VERDICT_TIME_LIMIT_EXCEEDED;
    case cms::judge::wire::Verdict::memory_limit_exceeded:
      return cms::v1::VERDICT_MEMORY_LIMIT_EXCEEDED;
    case cms::judge::wire::Verdict::runtime_error:
      return cms::v1::VERDICT_RUNTIME_ERROR;
    case cms::judge::wire::Verdict::compilation_error:
      return cms::v1::VERDICT_COMPILATION_ERROR;
    case cms::judge::wire::Verdict::output_limit_exceeded:
      return cms::v1::VERDICT_OUTPUT_LIMIT_EXCEEDED;
    case cms::judge::wire::Verdict::security_violation:
      return cms::v1::VERDICT_SECURITY_VIOLATION;
    case cms::judge::wire::Verdict::check_failed:
      return cms::v1::VERDICT_CHECK_FAILED;
    case cms::judge::wire::Verdict::system_failed:
      return cms::v1::VERDICT_SYSTEM_FAILED;
    case cms::judge::wire::Verdict::unspecified:
      return cms::v1::VERDICT_UNSPECIFIED;
  }
  return cms::v1::VERDICT_UNSPECIFIED;
}

inline auto to_proto_submission_status(SubmissionStatus status) noexcept
    -> cms::v1::SubmissionStatus {
  switch (status) {
    case SubmissionStatus::queued:
      return cms::v1::SUBMISSION_STATUS_QUEUED;
    case SubmissionStatus::compiling:
      return cms::v1::SUBMISSION_STATUS_COMPILING;
    case SubmissionStatus::running:
      return cms::v1::SUBMISSION_STATUS_RUNNING;
    case SubmissionStatus::finished:
      return cms::v1::SUBMISSION_STATUS_FINISHED;
    case SubmissionStatus::system_failed:
      return cms::v1::SUBMISSION_STATUS_SYSTEM_FAILED;
  }
  return cms::v1::SUBMISSION_STATUS_UNSPECIFIED;
}

inline auto to_wire_scoring_mode(cms::v1::ScoringMode mode)
    -> Result<cms::judge::wire::ScoringMode> {
  switch (mode) {
    case cms::v1::SCORING_MODE_BEST_PER_SUBTASK:
      return cms::judge::wire::ScoringMode::best_per_subtask;
    case cms::v1::SCORING_MODE_BEST_SINGLE_SUBMISSION:
      return cms::judge::wire::ScoringMode::best_single_submission;
    case cms::v1::SCORING_MODE_BINARY:
      return cms::judge::wire::ScoringMode::binary;
    default:
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "scoring_mode is unspecified"));
  }
}

inline auto scope_kind_token(cms::v1::ScoringScopeKind kind) -> Result<std::string> {
  switch (kind) {
    case cms::v1::SCORING_SCOPE_KIND_TASK:
      return std::string{"task"};
    case cms::v1::SCORING_SCOPE_KIND_CLASSROOM:
      return std::string{"classroom"};
    case cms::v1::SCORING_SCOPE_KIND_ASSIGNMENT:
      return std::string{"assignment"};
    default:
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "scope_kind is unspecified"));
  }
}

inline void set_timestamp_ms(google::protobuf::Timestamp* target, std::int64_t epoch_ms) {
  auto seconds = epoch_ms / 1000;
  auto millis = epoch_ms % 1000;
  if (millis < 0) {
    millis += 1000;
    seconds -= 1;
  }
  target->set_seconds(seconds);
  target->set_nanos(static_cast<std::int32_t>(millis * 1'000'000));
}

inline auto parse_pg_timestamp(std::string_view text, google::protobuf::Timestamp* target)
    -> Result<void> {
  const auto parse_fixed = [](std::string_view part, int& out) -> bool {
    if (part.empty() || part.size() > 4) {
      return false;
    }
    const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), out);
    return ec == std::errc{} && ptr == part.data() + part.size();
  };
  auto rest = text;
  const auto space = rest.find_first_of(" T");
  if (space == std::string_view::npos || space < 10) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed PostgreSQL timestamp"));
  }
  int year = 0;
  int month = 0;
  int day = 0;
  if (!parse_fixed(rest.substr(0, 4), year) || rest[4] != '-' ||
      !parse_fixed(rest.substr(5, 2), month) || rest[7] != '-' ||
      !parse_fixed(rest.substr(8, 2), day)) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed PostgreSQL date"));
  }
  rest = rest.substr(space + 1);
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (!parse_fixed(rest.substr(0, 2), hour) || rest.size() < 8 || rest[2] != ':' ||
      !parse_fixed(rest.substr(3, 2), minute) || rest[5] != ':' ||
      !parse_fixed(rest.substr(6, 2), second)) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed PostgreSQL time"));
  }
  rest = rest.substr(8);
  std::int32_t nanos = 0;
  if (!rest.empty() && rest.front() == '.') {
    rest = rest.substr(1);
    auto digits = std::string_view{};
    const auto end = rest.find_first_not_of("0123456789");
    digits = end == std::string_view::npos ? rest : rest.substr(0, end);
    if (digits.size() > 9) {
      digits = digits.substr(0, 9);
    }
    std::int32_t value = 0;
    for (const char ch : digits) {
      value = value * 10 + (ch - '0');
    }
    for (std::size_t i = digits.size(); i < 9; ++i) {
      value *= 10;
    }
    nanos = value;
    rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end);
  }
  std::int64_t offset_seconds = 0;
  if (!rest.empty() && (rest.front() == '+' || rest.front() == '-')) {
    const auto sign = rest.front() == '-' ? -1 : 1;
    rest = rest.substr(1);
    int tz_hours = 0;
    int tz_minutes = 0;
    if (rest.size() < 2 || !parse_fixed(rest.substr(0, 2), tz_hours)) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed PostgreSQL timezone"));
    }
    if (rest.size() >= 5 && rest[2] == ':') {
      if (!parse_fixed(rest.substr(3, 2), tz_minutes)) {
        return std::unexpected(Error::make(ErrorCode::internal, "malformed PostgreSQL timezone"));
      }
    }
    offset_seconds = sign * static_cast<std::int64_t>(tz_hours * 3600 + tz_minutes * 60);
    if (rest == "Z" || rest.empty()) {
      offset_seconds = 0;
    }
  } else if (rest == "Z") {
    offset_seconds = 0;
  }
  const auto adjusted_year = month <= 2 ? year - 1 : year;
  const auto era = (adjusted_year >= 0 ? adjusted_year : adjusted_year - 399) / 400;
  const auto year_of_era = static_cast<unsigned>(adjusted_year - era * 400);
  const auto month_pos = static_cast<unsigned>(month + (month > 2 ? -3 : 9));
  const auto day_of_year = (153U * month_pos + 2U) / 5U + static_cast<unsigned>(day) - 1U;
  const auto day_of_era =
      year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
  const auto days_since_epoch =
      static_cast<std::int64_t>(era) * 146097LL + static_cast<std::int64_t>(day_of_era) - 719468LL;
  const auto seconds = days_since_epoch * 86400LL +
                       static_cast<std::int64_t>(hour) * 3600LL +
                       static_cast<std::int64_t>(minute) * 60LL +
                       static_cast<std::int64_t>(second) - offset_seconds;
  target->set_seconds(seconds);
  target->set_nanos(nanos);
  return {};
}

}  // namespace cms::submission
