#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::judge::wire {

inline constexpr std::size_t MAX_EVENT_MESSAGE_BYTES = 4096;
inline constexpr std::size_t MAX_COMPILER_OUTPUT_BYTES = 64U * 1024U;
inline constexpr std::size_t MAX_JOB_ID_BYTES = 128;
inline constexpr std::string_view JUDGE_JOBS_SUBJECT_PREFIX = "cms.judge.jobs.";
inline constexpr std::string_view JUDGE_EVENTS_SUBJECT_PREFIX = "cms.judge.events.";
inline constexpr std::string_view JUDGE_JOB_PROTO_TYPE = "cms.v1.JudgeJob";
inline constexpr std::string_view JUDGE_EVENT_PROTO_TYPE = "cms.v1.JudgeEvent";
inline constexpr std::string_view SUBMISSION_GRADED_SUBJECT = "cms.domain.submission.graded";
inline constexpr std::string_view SUBMISSION_GRADED_PROTO_TYPE = "cms.v1.SubmissionGradedEvent";

enum class JudgeJobKind : std::uint8_t {
  unspecified = 0,
  submission = 1,
  certification = 2,
  generator_probe = 3,
};

enum class JudgeEventKind : std::uint8_t {
  unspecified = 0,
  compiling = 1,
  compiled = 2,
  test_finished = 3,
  subtask_finished = 4,
  run_finished = 5,
  system_failed = 6,
};

enum class TaskKind : std::uint8_t {
  unspecified = 0,
  batch = 1,
  interactive = 2,
  grader_linked = 3,
  output_only = 4,
};

enum class CheckerKind : std::uint8_t {
  unspecified = 0,
  standard = 1,
  token = 2,
  testlib = 3,
  interactive = 4,
};

enum class LanguageId : std::uint8_t {
  unspecified = 0,
  c17 = 1,
  cpp11 = 2,
  cpp14 = 3,
  cpp17 = 4,
  cpp20 = 5,
  cpp23 = 6,
  python3_cpython = 7,
  python3_pypy = 8,
  java_lts = 9,
  rust = 10,
};

enum class Verdict : std::uint8_t {
  unspecified = 0,
  ok = 1,
  wrong_answer = 2,
  wrong_format = 3,
  partially_correct = 4,
  time_limit_exceeded = 5,
  memory_limit_exceeded = 6,
  runtime_error = 7,
  compilation_error = 8,
  output_limit_exceeded = 9,
  security_violation = 10,
  check_failed = 11,
  system_failed = 12,
};

enum class ScoringMode : std::uint8_t {
  unspecified = 0,
  best_per_subtask = 1,
  best_single_submission = 2,
  binary = 3,
};

struct TaskVersionRef {
  std::string task_id;
  std::int32_t task_version{0};
};

struct ObjectRef {
  std::string bucket;
  std::string key;
  std::string sha256_hex;
  std::int64_t size_bytes{0};
};

struct JudgeJob {
  std::string job_id;
  JudgeJobKind job_kind{JudgeJobKind::unspecified};
  std::string submission_id;
  std::string run_id;
  TaskVersionRef task_ref;
  TaskKind task_kind{TaskKind::unspecified};
  CheckerKind checker_kind{CheckerKind::unspecified};
  LanguageId language{LanguageId::unspecified};
  ObjectRef source_ref;
  ObjectRef task_archive_ref;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t compile_time_limit_ms{0};
  std::int32_t compile_memory_limit_mb{0};
  std::int64_t output_limit_bytes{0};
  std::int64_t max_binary_bytes{0};
  bool fail_fast_subtask{true};
  ScoringMode scoring_mode{ScoringMode::best_per_subtask};
  std::string request_id;
  std::string traceparent;
  std::int64_t enqueued_at_epoch_ms{0};
};

struct JudgeEvent {
  std::string job_id;
  JudgeJobKind job_kind{JudgeJobKind::unspecified};
  std::string submission_id;
  std::string run_id;
  std::int64_t event_seq{0};
  JudgeEventKind event_kind{JudgeEventKind::unspecified};
  std::int32_t subtask_position{0};
  std::int32_t test_ordinal{0};
  Verdict verdict{Verdict::unspecified};
  std::int32_t time_ms{0};
  std::int32_t memory_kb{0};
  double score_fraction{0.0};
  double total_score{0.0};
  double max_score{0.0};
  bool short_circuited{false};
  std::string message;
  std::string compiler_output;
  std::string sandbox_profile_version;
  std::string cgroup_events_summary;
  std::string request_id;
  std::string traceparent;
  std::int64_t occurred_at_epoch_ms{0};
};

struct SubmissionGradedEvent {
  std::string submission_id;
  std::string run_id;
  std::string principal_id;
  TaskVersionRef task_ref;
  std::string classroom_id;
  std::string assignment_id;
  bool in_olympiad_window{false};
  Verdict verdict{Verdict::unspecified};
  double total_score{0.0};
  double max_score{0.0};
  std::int64_t finished_at_epoch_ms{0};
};

struct JudgeEventSubject {
  JudgeJobKind job_kind{JudgeJobKind::unspecified};
  std::string job_id;
};

/// @brief Returns the canonical DB/wire token for a language.
/// @param language Language identifier.
/// @return Lowercase token, or empty when unspecified.
[[nodiscard]] inline auto language_token(LanguageId language) noexcept -> std::string_view {
  switch (language) {
    case LanguageId::c17:
      return "c17";
    case LanguageId::cpp11:
      return "cpp11";
    case LanguageId::cpp14:
      return "cpp14";
    case LanguageId::cpp17:
      return "cpp17";
    case LanguageId::cpp20:
      return "cpp20";
    case LanguageId::cpp23:
      return "cpp23";
    case LanguageId::python3_cpython:
      return "python3_cpython";
    case LanguageId::python3_pypy:
      return "python3_pypy";
    case LanguageId::java_lts:
      return "java_lts";
    case LanguageId::rust:
      return "rust";
    case LanguageId::unspecified:
      return {};
  }
  return {};
}

/// @brief Fail-closed parser for a language token.
/// @param text Token from the DB or manifest.
/// @return Parsed identifier or `invalid_argument`.
[[nodiscard]] inline auto parse_language_token(std::string_view text) -> Result<LanguageId> {
  constexpr std::array<std::pair<std::string_view, LanguageId>, 10> TOKENS{{
      {"c17", LanguageId::c17},
      {"cpp11", LanguageId::cpp11},
      {"cpp14", LanguageId::cpp14},
      {"cpp17", LanguageId::cpp17},
      {"cpp20", LanguageId::cpp20},
      {"cpp23", LanguageId::cpp23},
      {"python3_cpython", LanguageId::python3_cpython},
      {"python3_pypy", LanguageId::python3_pypy},
      {"java_lts", LanguageId::java_lts},
      {"rust", LanguageId::rust},
  }};
  for (const auto& [token, value] : TOKENS) {
    if (token == text) {
      return value;
    }
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "unknown language token: " + std::string(text)));
}

/// @brief Returns the database token for a task kind.
/// @param kind Task kind.
/// @return `batch`, `interactive`, `grader_linked`, `output_only`, or empty when unspecified.
[[nodiscard]] inline auto task_kind_token(TaskKind kind) noexcept -> std::string_view {
  switch (kind) {
    case TaskKind::batch:
      return "batch";
    case TaskKind::interactive:
      return "interactive";
    case TaskKind::grader_linked:
      return "grader_linked";
    case TaskKind::output_only:
      return "output_only";
    case TaskKind::unspecified:
      return {};
  }
  return {};
}

/// @brief Fail-closed parser for a task kind token.
/// @param text Database spelling.
/// @return Task kind or `invalid_argument`.
[[nodiscard]] inline auto parse_task_kind_token(std::string_view text) -> Result<TaskKind> {
  for (const auto kind : {TaskKind::batch, TaskKind::interactive, TaskKind::grader_linked,
                          TaskKind::output_only}) {
    if (task_kind_token(kind) == text) {
      return kind;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown task kind token"));
}

/// @brief Returns the database token for a checker kind.
/// @param kind Checker kind.
/// @return `standard`, `token`, `testlib`, `interactive`, or empty when unspecified.
[[nodiscard]] inline auto checker_kind_token(CheckerKind kind) noexcept -> std::string_view {
  switch (kind) {
    case CheckerKind::standard:
      return "standard";
    case CheckerKind::token:
      return "token";
    case CheckerKind::testlib:
      return "testlib";
    case CheckerKind::interactive:
      return "interactive";
    case CheckerKind::unspecified:
      return {};
  }
  return {};
}

/// @brief Fail-closed parser for a checker kind token.
/// @param text Database spelling.
/// @return Checker kind or `invalid_argument`.
[[nodiscard]] inline auto parse_checker_kind_token(std::string_view text) -> Result<CheckerKind> {
  for (const auto kind : {CheckerKind::standard, CheckerKind::token, CheckerKind::testlib,
                          CheckerKind::interactive}) {
    if (checker_kind_token(kind) == text) {
      return kind;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown checker kind token"));
}

/// @brief Format a verdict as its database text.
/// @param verdict Verdict identifier.
/// @return Lowercase token, or empty when unspecified.
[[nodiscard]] inline auto verdict_token(Verdict verdict) noexcept -> std::string_view {
  switch (verdict) {
    case Verdict::ok:
      return "ok";
    case Verdict::wrong_answer:
      return "wrong_answer";
    case Verdict::wrong_format:
      return "wrong_format";
    case Verdict::partially_correct:
      return "partially_correct";
    case Verdict::time_limit_exceeded:
      return "time_limit_exceeded";
    case Verdict::memory_limit_exceeded:
      return "memory_limit_exceeded";
    case Verdict::runtime_error:
      return "runtime_error";
    case Verdict::compilation_error:
      return "compilation_error";
    case Verdict::output_limit_exceeded:
      return "output_limit_exceeded";
    case Verdict::security_violation:
      return "security_violation";
    case Verdict::check_failed:
      return "check_failed";
    case Verdict::system_failed:
      return "system_failed";
    case Verdict::unspecified:
      return {};
  }
  return {};
}

/// @brief Fail-closed parser for a verdict token.
/// @param text Verdict spelling.
/// @return Verdict or `invalid_argument`.
[[nodiscard]] inline auto parse_verdict_token(std::string_view text) -> Result<Verdict> {
  for (const auto value : {Verdict::ok, Verdict::wrong_answer, Verdict::wrong_format,
                           Verdict::partially_correct, Verdict::time_limit_exceeded,
                           Verdict::memory_limit_exceeded, Verdict::runtime_error,
                           Verdict::compilation_error, Verdict::output_limit_exceeded,
                           Verdict::security_violation, Verdict::check_failed,
                           Verdict::system_failed}) {
    if (verdict_token(value) == text) {
      return value;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown verdict token"));
}

/// @brief Truncates @p text at @p max_bytes without splitting a UTF-8 code point.
///
/// Any invalid byte terminates the result so the output is always well-formed UTF-8.
/// @param text Input text.
/// @param max_bytes Hard byte cap.
/// @return Valid UTF-8 prefix of at most @p max_bytes bytes.
[[nodiscard]] inline auto truncate_utf8(std::string_view text, std::size_t max_bytes) -> std::string {
  auto out = std::string{};
  out.reserve(max_bytes < text.size() ? max_bytes : text.size());
  std::size_t index = 0;
  while (index < text.size()) {
    const auto lead = static_cast<unsigned char>(text[index]);
    std::size_t length = 0;
    if (lead <= 0x7FU) {
      length = 1;
    } else if (lead >= 0xC2U && lead <= 0xDFU) {
      length = 2;
    } else if (lead >= 0xE0U && lead <= 0xEFU) {
      length = 3;
    } else if (lead >= 0xF0U && lead <= 0xF4U) {
      length = 4;
    } else {
      break;
    }
    if (index + length > text.size() || out.size() + length > max_bytes) {
      break;
    }
    auto valid = true;
    for (std::size_t offset = 1; offset < length; ++offset) {
      const auto next = static_cast<unsigned char>(text[index + offset]);
      if ((next & 0xC0U) != 0x80U) {
        valid = false;
        break;
      }
    }
    if (valid && length == 3) {
      const auto second = static_cast<unsigned char>(text[index + 1]);
      if ((lead == 0xE0U && second < 0xA0U) || (lead == 0xEDU && second >= 0xA0U)) {
        valid = false;
      }
    }
    if (valid && length == 4) {
      const auto second = static_cast<unsigned char>(text[index + 1]);
      if ((lead == 0xF0U && second < 0x90U) || (lead == 0xF4U && second >= 0x90U)) {
        valid = false;
      }
    }
    if (!valid) {
      break;
    }
    out.append(text.substr(index, length));
    index += length;
  }
  return out;
}

/// @brief Applies the 4 KiB message and 64 KiB compiler-output caps in place.
/// @param event Event whose text fields are truncated to valid UTF-8 within the caps.
inline void apply_event_caps(JudgeEvent& event) {
  event.message = truncate_utf8(event.message, MAX_EVENT_MESSAGE_BYTES);
  event.compiler_output = truncate_utf8(event.compiler_output, MAX_COMPILER_OUTPUT_BYTES);
}

/// @brief Returns the NATS subject token for a job kind.
/// @param kind Job kind.
/// @return `submission`, `certify`, `probe`, or empty when unspecified.
[[nodiscard]] inline auto job_kind_token(JudgeJobKind kind) noexcept -> std::string_view {
  switch (kind) {
    case JudgeJobKind::submission:
      return "submission";
    case JudgeJobKind::certification:
      return "certify";
    case JudgeJobKind::generator_probe:
      return "probe";
    case JudgeJobKind::unspecified:
      return {};
  }
  return {};
}

/// @brief Parses a job kind subject token.
/// @param token Subject token.
/// @return Job kind or `invalid_argument`.
[[nodiscard]] inline auto parse_job_kind_token(std::string_view token) -> Result<JudgeJobKind> {
  for (const auto kind : {JudgeJobKind::submission, JudgeJobKind::certification,
                          JudgeJobKind::generator_probe}) {
    if (job_kind_token(kind) == token) {
      return kind;
    }
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown judge job kind token"));
}

/// @brief Validates a job identifier as a single NATS subject token.
/// @param job_id Candidate identifier.
/// @return Success when non-empty, bounded, and free of separators and wildcards.
[[nodiscard]] inline auto validate_job_id(std::string_view job_id) -> Result<void> {
  if (job_id.empty() || job_id.size() > MAX_JOB_ID_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "job_id must be 1..128 bytes"));
  }
  for (const char ch : job_id) {
    const auto is_allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (!is_allowed) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "job_id contains a forbidden subject character"));
    }
  }
  return {};
}

/// @brief Builds the `CMS_JUDGE_JOBS` subject for a job kind.
/// @param kind Job kind.
/// @return `cms.judge.jobs.<kind>` or `invalid_argument` when unspecified.
[[nodiscard]] inline auto build_judge_job_subject(JudgeJobKind kind) -> Result<std::string> {
  const auto token = job_kind_token(kind);
  if (token.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge job kind is unspecified"));
  }
  return std::string{JUDGE_JOBS_SUBJECT_PREFIX} + std::string{token};
}

/// @brief Parses a `CMS_JUDGE_JOBS` subject into its job kind.
/// @param subject NATS subject `cms.judge.jobs.<kind>`.
/// @return Job kind or `invalid_argument` for an unknown or malformed subject.
[[nodiscard]] inline auto parse_judge_job_subject(std::string_view subject)
    -> Result<JudgeJobKind> {
  if (!subject.starts_with(JUDGE_JOBS_SUBJECT_PREFIX)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "not a judge job subject"));
  }
  return parse_job_kind_token(subject.substr(JUDGE_JOBS_SUBJECT_PREFIX.size()));
}

/// @brief Builds `cms.judge.events.<job_kind>.<job_id>` with a validated single-token job id.
/// @param kind Job kind.
/// @param job_id Job identifier containing no dots or wildcards.
/// @return Event subject or `invalid_argument`.
[[nodiscard]] inline auto build_judge_event_subject(JudgeJobKind kind, std::string_view job_id)
    -> Result<std::string> {
  const auto token = job_kind_token(kind);
  if (token.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge job kind is unspecified"));
  }
  if (auto valid = validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return std::string{JUDGE_EVENTS_SUBJECT_PREFIX} + std::string{token} + "." + std::string{job_id};
}

/// @brief Parses an event subject back into job kind and job id.
/// @param subject NATS subject.
/// @return Parsed subject or `invalid_argument` when the shape is not exact.
[[nodiscard]] inline auto parse_judge_event_subject(std::string_view subject)
    -> Result<JudgeEventSubject> {
  if (!subject.starts_with(JUDGE_EVENTS_SUBJECT_PREFIX)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "not a judge event subject"));
  }
  const auto rest = subject.substr(JUDGE_EVENTS_SUBJECT_PREFIX.size());
  const auto separator = rest.find('.');
  if (separator == std::string_view::npos || rest.find('.', separator + 1) != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge event subject must have two tokens"));
  }
  auto kind = parse_job_kind_token(rest.substr(0, separator));
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
  }
  const auto job_id = rest.substr(separator + 1);
  if (auto valid = validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return JudgeEventSubject{.job_kind = *kind, .job_id = std::string{job_id}};
}

namespace detail {

inline void append_varint(std::vector<std::byte>& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::byte>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<std::byte>(value));
}

inline void append_tag(std::vector<std::byte>& out, std::uint32_t field, std::uint32_t wire) {
  append_varint(out, (static_cast<std::uint64_t>(field) << 3U) | wire);
}

inline void append_bytes(std::vector<std::byte>& out, std::uint32_t field,
                         std::span<const std::byte> data) {
  append_tag(out, field, 2U);
  append_varint(out, data.size());
  out.insert(out.end(), data.begin(), data.end());
}

inline void append_string(std::vector<std::byte>& out, std::uint32_t field, std::string_view text) {
  append_bytes(out, field, std::span<const std::byte>(
                               reinterpret_cast<const std::byte*>(text.data()), text.size()));
}

inline void append_uint(std::vector<std::byte>& out, std::uint32_t field, std::uint64_t value) {
  append_tag(out, field, 0U);
  append_varint(out, value);
}

inline void append_double(std::vector<std::byte>& out, std::uint32_t field, double value) {
  append_tag(out, field, 1U);
  const auto bits = std::bit_cast<std::uint64_t>(value);
  for (std::size_t shift = 0; shift < 64U; shift += 8U) {
    out.push_back(static_cast<std::byte>((bits >> shift) & 0xFFU));
  }
}

inline void append_timestamp(std::vector<std::byte>& out, std::uint32_t field,
                             std::int64_t epoch_ms) {
  auto inner = std::vector<std::byte>{};
  const auto seconds = epoch_ms / 1000;
  const auto nanos = static_cast<std::int32_t>((epoch_ms % 1000) * 1'000'000);
  if (seconds != 0) {
    append_uint(inner, 1U, static_cast<std::uint64_t>(seconds));
  }
  if (nanos != 0) {
    append_uint(inner, 2U, static_cast<std::uint64_t>(nanos));
  }
  append_bytes(out, field, inner);
}

inline void append_task_ref(std::vector<std::byte>& out, std::uint32_t field,
                            const TaskVersionRef& ref) {
  auto inner = std::vector<std::byte>{};
  if (!ref.task_id.empty()) {
    append_string(inner, 1U, ref.task_id);
  }
  if (ref.task_version != 0) {
    append_uint(inner, 2U, static_cast<std::uint64_t>(ref.task_version));
  }
  append_bytes(out, field, inner);
}

inline void append_object_ref(std::vector<std::byte>& out, std::uint32_t field,
                              const ObjectRef& ref) {
  auto inner = std::vector<std::byte>{};
  if (!ref.bucket.empty()) {
    append_string(inner, 1U, ref.bucket);
  }
  if (!ref.key.empty()) {
    append_string(inner, 2U, ref.key);
  }
  if (!ref.sha256_hex.empty()) {
    append_string(inner, 3U, ref.sha256_hex);
  }
  if (ref.size_bytes != 0) {
    append_uint(inner, 4U, static_cast<std::uint64_t>(ref.size_bytes));
  }
  append_bytes(out, field, inner);
}

class Reader {
 public:
  explicit Reader(std::span<const std::byte> data) noexcept : data_(data) {}

  [[nodiscard]] auto is_done() const noexcept -> bool { return pos_ >= data_.size(); }

  [[nodiscard]] auto read_varint() -> Result<std::uint64_t> {
    std::uint64_t value = 0;
    std::uint32_t shift = 0;
    while (true) {
      if (pos_ >= data_.size() || shift > 63U) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated varint"));
      }
      const auto byte = static_cast<std::uint8_t>(data_[pos_++]);
      value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
      if ((byte & 0x80U) == 0) {
        return value;
      }
      shift += 7U;
    }
  }

  [[nodiscard]] auto read_tag() -> Result<std::pair<std::uint32_t, std::uint32_t>> {
    auto tag = read_varint();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    const auto field = static_cast<std::uint32_t>(*tag >> 3U);
    const auto wire = static_cast<std::uint32_t>(*tag & 0x07U);
    if (field == 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "protobuf field number zero"));
    }
    return std::pair{field, wire};
  }

  [[nodiscard]] auto read_fixed64() -> Result<std::uint64_t> {
    if (pos_ + 8 > data_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated fixed64"));
    }
    std::uint64_t value = 0;
    for (std::size_t shift = 0; shift < 64U; shift += 8U) {
      value |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(data_[pos_++])) << shift;
    }
    return value;
  }

  [[nodiscard]] auto read_length() -> Result<std::size_t> {
    auto length = read_varint();
    if (!length.has_value()) {
      return std::unexpected(length.error());
    }
    if (*length > data_.size() - pos_) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "length exceeds message"));
    }
    return static_cast<std::size_t>(*length);
  }

  [[nodiscard]] auto read_span(std::size_t length) -> Result<std::span<const std::byte>> {
    if (length > data_.size() - pos_) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated field"));
    }
    auto view = data_.subspan(pos_, length);
    pos_ += length;
    return view;
  }

  [[nodiscard]] auto read_string() -> Result<std::string> {
    auto length = read_length();
    if (!length.has_value()) {
      return std::unexpected(length.error());
    }
    auto view = read_span(*length);
    if (!view.has_value()) {
      return std::unexpected(view.error());
    }
    return std::string{reinterpret_cast<const char*>(view->data()), view->size()};
  }

  [[nodiscard]] auto skip(std::uint32_t wire) -> Result<void> {
    switch (wire) {
      case 0U: {
        auto skipped = read_varint();
        return skipped.has_value() ? Result<void>{} : std::unexpected(skipped.error());
      }
      case 1U: {
        auto skipped = read_fixed64();
        return skipped.has_value() ? Result<void>{} : std::unexpected(skipped.error());
      }
      case 2U: {
        auto length = read_length();
        if (!length.has_value()) {
          return std::unexpected(length.error());
        }
        auto skipped = read_span(*length);
        return skipped.has_value() ? Result<void>{} : std::unexpected(skipped.error());
      }
      case 5U: {
        if (pos_ + 4 > data_.size()) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated fixed32"));
        }
        pos_ += 4;
        return {};
      }
      default:
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unsupported protobuf wire type"));
    }
  }

 private:
  std::span<const std::byte> data_;
  std::size_t pos_{0};
};

template <class T>
inline auto read_enum(Reader& reader, T& field) -> Result<void> {
  auto raw = reader.read_varint();
  if (!raw.has_value()) {
    return std::unexpected(raw.error());
  }
  if (*raw > 255U) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "enum value out of range"));
  }
  field = static_cast<T>(*raw);
  return {};
}

template <class T>
inline auto read_fixed64(Reader& reader, T& field) -> Result<void> {
  auto bits = reader.read_fixed64();
  if (!bits.has_value()) {
    return std::unexpected(bits.error());
  }
  if constexpr (std::is_same_v<T, double>) {
    field = std::bit_cast<double>(*bits);
  } else {
    field = static_cast<T>(*bits);
  }
  return {};
}

template <class T>
inline auto read_uint(Reader& reader, T& field) -> Result<void> {
  auto raw = reader.read_varint();
  if (!raw.has_value()) {
    return std::unexpected(raw.error());
  }
  field = static_cast<T>(*raw);
  return {};
}

inline auto decode_timestamp(std::span<const std::byte> payload) -> Result<std::int64_t> {
  auto inner = Reader{payload};
  auto seconds = std::uint64_t{0};
  auto nanos = std::uint64_t{0};
  while (!inner.is_done()) {
    auto tag = inner.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->first == 1U && tag->second == 0U) {
      auto value = inner.read_varint();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      seconds = *value;
    } else if (tag->first == 2U && tag->second == 0U) {
      auto value = inner.read_varint();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      nanos = *value;
    } else {
      auto skipped = inner.skip(tag->second);
      if (!skipped.has_value()) {
        return std::unexpected(skipped.error());
      }
    }
  }
  constexpr auto MAX_SECONDS = static_cast<std::uint64_t>(
      std::numeric_limits<std::int64_t>::max() / 1000);
  if (seconds > MAX_SECONDS || nanos >= 1'000'000'000ULL) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "protobuf timestamp is out of range"));
  }
  return static_cast<std::int64_t>(seconds * 1000ULL + nanos / 1'000'000ULL);
}

}  // namespace detail

/// @brief Encodes `cms.v1.JudgeJob` with the mandatory wire framing fields.
/// @param job Job description.
/// @return Raw protobuf bytes.
[[nodiscard]] inline auto encode_judge_job(const JudgeJob& job) -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  detail::append_string(out, 1U, job.job_id);
  detail::append_uint(out, 2U, static_cast<std::uint8_t>(job.job_kind));
  detail::append_string(out, 3U, job.submission_id);
  detail::append_string(out, 4U, job.run_id);
  detail::append_task_ref(out, 5U, job.task_ref);
  detail::append_uint(out, 6U, static_cast<std::uint8_t>(job.task_kind));
  detail::append_uint(out, 7U, static_cast<std::uint8_t>(job.checker_kind));
  detail::append_uint(out, 8U, static_cast<std::uint8_t>(job.language));
  detail::append_object_ref(out, 9U, job.source_ref);
  detail::append_object_ref(out, 10U, job.task_archive_ref);
  detail::append_uint(out, 11U, static_cast<std::uint64_t>(job.time_limit_ms));
  detail::append_uint(out, 12U, static_cast<std::uint64_t>(job.memory_used_limit_mb));
  detail::append_uint(out, 13U, static_cast<std::uint64_t>(job.memory_reserved_limit_mb));
  detail::append_uint(out, 14U, static_cast<std::uint64_t>(job.compile_time_limit_ms));
  detail::append_uint(out, 15U, static_cast<std::uint64_t>(job.compile_memory_limit_mb));
  detail::append_uint(out, 16U, static_cast<std::uint64_t>(job.output_limit_bytes));
  detail::append_uint(out, 17U, static_cast<std::uint64_t>(job.max_binary_bytes));
  detail::append_uint(out, 18U, job.fail_fast_subtask ? 1U : 0U);
  detail::append_uint(out, 19U, static_cast<std::uint8_t>(job.scoring_mode));
  detail::append_string(out, 20U, job.request_id);
  detail::append_string(out, 21U, job.traceparent);
  detail::append_timestamp(out, 22U, job.enqueued_at_epoch_ms);
  return out;
}

/// @brief Decodes a raw `cms.v1.JudgeJob` payload.
/// @param payload Raw protobuf bytes from NATS.
/// @return Decoded job or `invalid_argument` on malformed wire data.
[[nodiscard]] inline auto decode_judge_job(std::span<const std::byte> payload)
    -> Result<JudgeJob> {
  auto job = JudgeJob{};
  auto reader = detail::Reader{payload};
  while (!reader.is_done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    const auto [field, wire_type] = *tag;
    Result<void> step{};
    switch (field) {
      case 1U:
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for job_id"));
        }
        if (auto text = reader.read_string(); text.has_value()) {
          job.job_id = std::move(*text);
        } else {
          step = std::unexpected(text.error());
        }
        break;
      case 2U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for job_kind"));
        }
        step = detail::read_enum(reader, job.job_kind);
        break;
      case 3U:
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for submission_id"));
        }
        if (auto text = reader.read_string(); text.has_value()) {
          job.submission_id = std::move(*text);
        } else {
          step = std::unexpected(text.error());
        }
        break;
      case 4U:
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for run_id"));
        }
        if (auto text = reader.read_string(); text.has_value()) {
          job.run_id = std::move(*text);
        } else {
          step = std::unexpected(text.error());
        }
        break;
      case 5U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for task_ref"));
        }
        auto length = reader.read_length();
        if (!length.has_value()) {
          return std::unexpected(length.error());
        }
        auto nested = reader.read_span(*length);
        if (!nested.has_value()) {
          return std::unexpected(nested.error());
        }
        auto inner = detail::Reader{*nested};
        while (!inner.is_done()) {
          auto inner_tag = inner.read_tag();
          if (!inner_tag.has_value()) {
            return std::unexpected(inner_tag.error());
          }
          if (inner_tag->first == 1U && inner_tag->second == 2U) {
            auto text = inner.read_string();
            if (!text.has_value()) {
              return std::unexpected(text.error());
            }
            job.task_ref.task_id = std::move(*text);
          } else if (inner_tag->first == 2U && inner_tag->second == 0U) {
            auto value = detail::read_uint(inner, job.task_ref.task_version);
            if (!value.has_value()) {
              return std::unexpected(value.error());
            }
          } else {
            auto skipped = inner.skip(inner_tag->second);
            if (!skipped.has_value()) {
              return std::unexpected(skipped.error());
            }
          }
        }
        break;
      }
      case 6U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for task_kind"));
        }
        step = detail::read_enum(reader, job.task_kind);
        break;
      case 7U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for checker_kind"));
        }
        step = detail::read_enum(reader, job.checker_kind);
        break;
      case 8U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for language"));
        }
        step = detail::read_enum(reader, job.language);
        break;
      case 9U:
      case 10U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for object ref"));
        }
        auto length = reader.read_length();
        if (!length.has_value()) {
          return std::unexpected(length.error());
        }
        auto nested = reader.read_span(*length);
        if (!nested.has_value()) {
          return std::unexpected(nested.error());
        }
        auto& target = field == 9U ? job.source_ref : job.task_archive_ref;
        auto inner = detail::Reader{*nested};
        while (!inner.is_done()) {
          auto inner_tag = inner.read_tag();
          if (!inner_tag.has_value()) {
            return std::unexpected(inner_tag.error());
          }
          if (inner_tag->second == 2U && inner_tag->first <= 3U) {
            auto text = inner.read_string();
            if (!text.has_value()) {
              return std::unexpected(text.error());
            }
            if (inner_tag->first == 1U) {
              target.bucket = std::move(*text);
            } else if (inner_tag->first == 2U) {
              target.key = std::move(*text);
            } else {
              target.sha256_hex = std::move(*text);
            }
          } else if (inner_tag->first == 4U && inner_tag->second == 0U) {
            auto value = detail::read_uint(inner, target.size_bytes);
            if (!value.has_value()) {
              return std::unexpected(value.error());
            }
          } else {
            auto skipped = inner.skip(inner_tag->second);
            if (!skipped.has_value()) {
              return std::unexpected(skipped.error());
            }
          }
        }
        break;
      }
      case 11U:
      case 12U:
      case 13U:
      case 14U:
      case 15U: {
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for limit"));
        }
        auto raw = reader.read_varint();
        if (!raw.has_value()) {
          return std::unexpected(raw.error());
        }
        switch (field) {
          case 11U:
            job.time_limit_ms = static_cast<std::int32_t>(*raw);
            break;
          case 12U:
            job.memory_used_limit_mb = static_cast<std::int32_t>(*raw);
            break;
          case 13U:
            job.memory_reserved_limit_mb = static_cast<std::int32_t>(*raw);
            break;
          case 14U:
            job.compile_time_limit_ms = static_cast<std::int32_t>(*raw);
            break;
          default:
            job.compile_memory_limit_mb = static_cast<std::int32_t>(*raw);
            break;
        }
        break;
      }
      case 16U:
      case 17U: {
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for byte limit"));
        }
        auto raw = reader.read_varint();
        if (!raw.has_value()) {
          return std::unexpected(raw.error());
        }
        if (field == 16U) {
          job.output_limit_bytes = static_cast<std::int64_t>(*raw);
        } else {
          job.max_binary_bytes = static_cast<std::int64_t>(*raw);
        }
        break;
      }
      case 18U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for fail_fast"));
        }
        step = detail::read_uint(reader, job.fail_fast_subtask);
        break;
      case 19U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for scoring_mode"));
        }
        step = detail::read_enum(reader, job.scoring_mode);
        break;
      case 20U:
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for request_id"));
        }
        if (auto text = reader.read_string(); text.has_value()) {
          job.request_id = std::move(*text);
        } else {
          step = std::unexpected(text.error());
        }
        break;
      case 21U:
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for traceparent"));
        }
        if (auto text = reader.read_string(); text.has_value()) {
          job.traceparent = std::move(*text);
        } else {
          step = std::unexpected(text.error());
        }
        break;
      case 22U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for enqueued_at"));
        }
        auto length = reader.read_length();
        if (!length.has_value()) {
          return std::unexpected(length.error());
        }
        auto nested = reader.read_span(*length);
        if (!nested.has_value()) {
          return std::unexpected(nested.error());
        }
        auto timestamp = detail::decode_timestamp(*nested);
        if (!timestamp.has_value()) {
          return std::unexpected(timestamp.error());
        }
        job.enqueued_at_epoch_ms = *timestamp;
        break;
      }
      default:
        step = reader.skip(wire_type);
        break;
    }
    if (!step.has_value()) {
      return std::unexpected(step.error());
    }
  }
  return job;
}

/// @brief Encodes `cms.v1.JudgeEvent` after applying the 4 KiB/64 KiB caps.
/// @param event Event fields.
/// @return Raw protobuf bytes.
[[nodiscard]] inline auto encode_judge_event(JudgeEvent event) -> std::vector<std::byte> {
  apply_event_caps(event);
  auto out = std::vector<std::byte>{};
  detail::append_string(out, 1U, event.job_id);
  detail::append_uint(out, 2U, static_cast<std::uint8_t>(event.job_kind));
  detail::append_string(out, 3U, event.submission_id);
  detail::append_string(out, 4U, event.run_id);
  detail::append_uint(out, 5U, static_cast<std::uint64_t>(event.event_seq));
  detail::append_uint(out, 6U, static_cast<std::uint8_t>(event.event_kind));
  detail::append_uint(out, 7U, static_cast<std::uint64_t>(event.subtask_position));
  detail::append_uint(out, 8U, static_cast<std::uint64_t>(event.test_ordinal));
  detail::append_uint(out, 9U, static_cast<std::uint8_t>(event.verdict));
  detail::append_uint(out, 10U, static_cast<std::uint64_t>(event.time_ms));
  detail::append_uint(out, 11U, static_cast<std::uint64_t>(event.memory_kb));
  detail::append_double(out, 12U, event.score_fraction);
  detail::append_double(out, 13U, event.total_score);
  detail::append_double(out, 14U, event.max_score);
  detail::append_uint(out, 15U, event.short_circuited ? 1U : 0U);
  detail::append_string(out, 16U, event.message);
  detail::append_string(out, 17U, event.compiler_output);
  detail::append_string(out, 18U, event.sandbox_profile_version);
  detail::append_string(out, 19U, event.cgroup_events_summary);
  detail::append_string(out, 20U, event.request_id);
  detail::append_string(out, 21U, event.traceparent);
  detail::append_timestamp(out, 22U, event.occurred_at_epoch_ms);
  return out;
}

/// @brief Decodes a raw `cms.v1.JudgeEvent` payload.
/// @param payload Raw protobuf bytes from NATS.
/// @return Decoded event or `invalid_argument` on malformed wire data.
[[nodiscard]] inline auto decode_judge_event(std::span<const std::byte> payload)
    -> Result<JudgeEvent> {
  auto event = JudgeEvent{};
  auto reader = detail::Reader{payload};
  while (!reader.is_done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    const auto [field, wire_type] = *tag;
    Result<void> step{};
    switch (field) {
      case 1U:
      case 3U:
      case 4U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for event id"));
        }
        auto text = reader.read_string();
        if (!text.has_value()) {
          return std::unexpected(text.error());
        }
        if (field == 1U) {
          event.job_id = std::move(*text);
        } else if (field == 3U) {
          event.submission_id = std::move(*text);
        } else {
          event.run_id = std::move(*text);
        }
        break;
      }
      case 2U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for job_kind"));
        }
        step = detail::read_enum(reader, event.job_kind);
        break;
      case 5U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for event_seq"));
        }
        step = detail::read_uint(reader, event.event_seq);
        break;
      case 6U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for event_kind"));
        }
        step = detail::read_enum(reader, event.event_kind);
        break;
      case 7U:
      case 8U:
      case 10U:
      case 11U: {
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for metric"));
        }
        auto raw = reader.read_varint();
        if (!raw.has_value()) {
          return std::unexpected(raw.error());
        }
        const auto value = static_cast<std::int32_t>(*raw);
        if (field == 7U) {
          event.subtask_position = value;
        } else if (field == 8U) {
          event.test_ordinal = value;
        } else if (field == 10U) {
          event.time_ms = value;
        } else {
          event.memory_kb = value;
        }
        break;
      }
      case 9U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for verdict"));
        }
        step = detail::read_enum(reader, event.verdict);
        break;
      case 12U:
      case 13U:
      case 14U: {
        if (wire_type != 1U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for score"));
        }
        auto value = reader.read_fixed64();
        if (!value.has_value()) {
          return std::unexpected(value.error());
        }
        const auto score = std::bit_cast<double>(*value);
        if (!std::isfinite(score)) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "non-finite score"));
        }
        if (field == 12U) {
          event.score_fraction = score;
        } else if (field == 13U) {
          event.total_score = score;
        } else {
          event.max_score = score;
        }
        break;
      }
      case 15U:
        if (wire_type != 0U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for short_circuited"));
        }
        step = detail::read_uint(reader, event.short_circuited);
        break;
      case 16U:
      case 17U:
      case 18U:
      case 19U:
      case 20U:
      case 21U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for event text"));
        }
        auto text = reader.read_string();
        if (!text.has_value()) {
          return std::unexpected(text.error());
        }
        switch (field) {
          case 16U:
            event.message = std::move(*text);
            break;
          case 17U:
            event.compiler_output = std::move(*text);
            break;
          case 18U:
            event.sandbox_profile_version = std::move(*text);
            break;
          case 19U:
            event.cgroup_events_summary = std::move(*text);
            break;
          case 20U:
            event.request_id = std::move(*text);
            break;
          default:
            event.traceparent = std::move(*text);
            break;
        }
        break;
      }
      case 22U: {
        if (wire_type != 2U) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "bad wire type for occurred_at"));
        }
        auto length = reader.read_length();
        if (!length.has_value()) {
          return std::unexpected(length.error());
        }
        auto nested = reader.read_span(*length);
        if (!nested.has_value()) {
          return std::unexpected(nested.error());
        }
        auto timestamp = detail::decode_timestamp(*nested);
        if (!timestamp.has_value()) {
          return std::unexpected(timestamp.error());
        }
        event.occurred_at_epoch_ms = *timestamp;
        break;
      }
      default:
        step = reader.skip(wire_type);
        break;
    }
    if (!step.has_value()) {
      return std::unexpected(step.error());
    }
  }
  apply_event_caps(event);
  return event;
}

/// @brief Encodes `cms.v1.SubmissionGradedEvent` for the transactional outbox.
/// @param event Domain event fields.
/// @return Raw protobuf bytes.
[[nodiscard]] inline auto encode_submission_graded_event(const SubmissionGradedEvent& event)
    -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  detail::append_string(out, 1U, event.submission_id);
  detail::append_string(out, 2U, event.run_id);
  detail::append_string(out, 3U, event.principal_id);
  detail::append_task_ref(out, 4U, event.task_ref);
  detail::append_string(out, 5U, event.classroom_id);
  detail::append_string(out, 6U, event.assignment_id);
  detail::append_uint(out, 7U, event.in_olympiad_window ? 1U : 0U);
  detail::append_uint(out, 8U, static_cast<std::uint8_t>(event.verdict));
  detail::append_double(out, 9U, event.total_score);
  detail::append_double(out, 10U, event.max_score);
  detail::append_timestamp(out, 11U, event.finished_at_epoch_ms);
  return out;
}

/// @brief Encodes `cms.v1.ObjectRef` for outbox payloads such as source deletion events.
/// @param ref Object reference fields.
/// @return Raw protobuf bytes.
[[nodiscard]] inline auto encode_object_ref(const ObjectRef& ref) -> std::vector<std::byte> {
  auto out = std::vector<std::byte>{};
  if (!ref.bucket.empty()) {
    detail::append_string(out, 1U, ref.bucket);
  }
  if (!ref.key.empty()) {
    detail::append_string(out, 2U, ref.key);
  }
  if (!ref.sha256_hex.empty()) {
    detail::append_string(out, 3U, ref.sha256_hex);
  }
  if (ref.size_bytes != 0) {
    detail::append_uint(out, 4U, static_cast<std::uint64_t>(ref.size_bytes));
  }
  return out;
}

/// @brief Decodes a `cms.v1.ObjectRef` message.
/// @param payload Raw protobuf bytes.
/// @return Decoded reference or `invalid_argument` on malformed wire data.
[[nodiscard]] inline auto decode_object_ref(std::span<const std::byte> payload) -> Result<ObjectRef> {
  auto ref = ObjectRef{};
  auto reader = detail::Reader{payload};
  while (!reader.is_done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    const auto [field, wire_type] = *tag;
    if (field >= 1U && field <= 3U && wire_type == 2U) {
      auto text = reader.read_string();
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      if (field == 1U) {
        ref.bucket = std::move(*text);
      } else if (field == 2U) {
        ref.key = std::move(*text);
      } else {
        ref.sha256_hex = std::move(*text);
      }
    } else if (field == 4U && wire_type == 0U) {
      auto size = reader.read_varint();
      if (!size.has_value()) {
        return std::unexpected(size.error());
      }
      if (*size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "object ref size out of range"));
      }
      ref.size_bytes = static_cast<std::int64_t>(*size);
    } else {
      auto skipped = reader.skip(wire_type);
      if (!skipped.has_value()) {
        return std::unexpected(skipped.error());
      }
    }
  }
  return ref;
}

}  // namespace cms::judge::wire
