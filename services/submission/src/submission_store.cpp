#include <cms/submission/submission_store.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/bus/nats_bus.hpp>
#include <cms/db/outbox_store.hpp>
#include <cms/judge/archive.hpp>
#include <cms/submission/domain_events.hpp>

namespace cms::submission {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto is_uuid_text(std::string_view text) noexcept -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t index = 0; index < text.size(); ++index) {
    const char ch = text[index];
    if (index == 8 || index == 13 || index == 18 || index == 23) {
      if (ch != '-') {
        return false;
      }
      continue;
    }
    const auto is_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                        (ch >= 'A' && ch <= 'F');
    if (!is_hex) {
      return false;
    }
  }
  return true;
}

auto sha256_hex(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    const auto value = static_cast<unsigned int>(byte);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto new_uuid() -> Result<std::string> {
  std::array<unsigned char, 16> bytes{};
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  randombytes_buf(bytes.data(), bytes.size());
  bytes[6] = static_cast<unsigned char>((static_cast<unsigned int>(bytes[6]) & 0x0FU) | 0x70U);
  bytes[8] = static_cast<unsigned char>((static_cast<unsigned int>(bytes[8]) & 0x3FU) | 0x80U);
  std::string out;
  out.reserve(36);
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    if (index == 4 || index == 6 || index == 8 || index == 10) {
      out.push_back('-');
    }
    const auto value = static_cast<unsigned int>(bytes[index]);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto random_traceparent() -> std::string {
  std::array<unsigned char, 24> bytes{};
  randombytes_buf(bytes.data(), bytes.size());
  auto out = std::string{"00-"};
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    if (index == 16) {
      out.push_back('-');
    }
    const auto value = static_cast<unsigned int>(bytes[index]);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  out += "-01";
  return out;
}

auto fnv1a(std::string_view text) noexcept -> std::int64_t {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const char ch : text) {
    hash ^= static_cast<unsigned char>(ch);
    hash *= 1099511628211ULL;
  }
  return static_cast<std::int64_t>(hash);
}

auto fingerprint_fields(std::span<const std::string_view> fields) -> std::string {
  auto canonical = std::string{};
  for (const auto field : fields) {
    canonical += std::to_string(field.size());
    canonical.push_back(':');
    canonical.append(field);
    canonical.push_back('|');
  }
  return sha256_hex(canonical);
}

auto fingerprint_strings(std::span<const std::string> fields) -> std::string {
  auto views = std::vector<std::string_view>{};
  views.reserve(fields.size());
  for (const auto& field : fields) {
    views.push_back(field);
  }
  return fingerprint_fields(views);
}

auto is_true_text(std::string_view text) noexcept -> bool {
  return text == "t" || text == "true";
}

auto has_nul(std::string_view text) noexcept -> bool {
  return text.find('\0') != std::string_view::npos;
}

auto parse_int64_text(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
  if (converted.ec != std::errc{} || converted.ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed integer column"));
  }
  return value;
}

auto parse_int32_text(std::string_view text) -> Result<std::int32_t> {
  auto value = parse_int64_text(text);
  if (!value.has_value()) {
    return std::unexpected(value.error());
  }
  return static_cast<std::int32_t>(*value);
}

auto parse_double_text(std::string_view text) -> Result<double> {
  double value = 0.0;
  const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
  if (converted.ec != std::errc{} || converted.ptr != text.data() + text.size() ||
      !std::isfinite(value)) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed float column"));
  }
  return value;
}

auto validate_idempotency_key(std::string_view key) -> Result<void> {
  if (key.empty() || key.size() > MAX_IDEMPOTENCY_KEY_BYTES || has_nul(key)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "idempotency_key must be 1..256 bytes without NUL"));
  }
  return {};
}

auto validate_uuid_or_empty(std::string_view text, std::string_view field) -> Result<void> {
  if (!text.empty() && !is_uuid_text(text)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       std::string{field} + " must be a UUID"));
  }
  return {};
}

auto validate_wire_metadata(std::string_view request_id, std::string_view traceparent)
    -> Result<void> {
  if (request_id.empty() || has_nul(request_id) || request_id.size() > 256) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "request_id must be 1..256 bytes without NUL"));
  }
  auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = "cms-submission-request",
      .traceparent = std::string{traceparent},
      .request_id = std::string{request_id},
      .proto_type = "cms.v1.JudgeJob",
  });
  if (!headers.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "traceparent is invalid: " + headers.error().message));
  }
  return {};
}

auto require_capability(const cms::authz::ActorContext& actor, cms::authz::Capability capability,
                        std::string_view message) -> Result<void> {
  if (!actor.effective_caps.has(capability)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, message));
  }
  return {};
}

// Only admin and the machine service identity are privileged; a teacher is a human staff actor
// that must pass the same capability and ownership checks as a learner, never the service bypass.
auto is_privileged_kind(cms::authz::ActorKind kind) noexcept -> bool {
  return kind == cms::authz::ActorKind::admin || kind == cms::authz::ActorKind::service;
}

auto is_own_scoped_kind(cms::authz::ActorKind kind) noexcept -> bool {
  return kind == cms::authz::ActorKind::learner || kind == cms::authz::ActorKind::teacher;
}

auto require_kind(const cms::authz::ActorContext& actor, bool allow_human,
                  std::string_view message) -> Result<void> {
  if (is_privileged_kind(actor.kind) || (allow_human && is_own_scoped_kind(actor.kind))) {
    return {};
  }
  return std::unexpected(Error::make(ErrorCode::permission_denied, message));
}

auto check_idempotency(db::PgTransaction& tx, std::string_view rpc_name,
                       std::string_view idempotency_key, std::string_view fingerprint)
    -> Result<std::optional<std::string>> {
  const std::array<db::PgParam, 3> params{db::PgParam::text(SUBMISSION_CALLER_SERVICE),
                                          db::PgParam::text(rpc_name),
                                          db::PgParam::text(idempotency_key)};
  auto result = tx.exec_params(
      "SELECT response_ref FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at > now()",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return std::optional<std::string>{};
  }
  const auto stored = result->text(0, 0);
  if (stored.size() <= 65U || stored.substr(0, 64) != fingerprint || stored[64] != ':') {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "idempotency_key reused with a different request"));
  }
  return std::optional<std::string>{std::string{stored.substr(65)}};
}

auto record_idempotency(db::PgTransaction& tx, std::string_view rpc_name,
                        std::string_view idempotency_key, std::string_view fingerprint,
                        std::string_view response_ref) -> Result<void> {
  const std::array<db::PgParam, 5> params{
      db::PgParam::text(SUBMISSION_CALLER_SERVICE), db::PgParam::text(rpc_name),
      db::PgParam::text(idempotency_key),
      db::PgParam::text(std::string{fingerprint} + ":" + std::string{response_ref}),
      db::PgParam::int32(static_cast<std::int32_t>(IDEMPOTENCY_TTL_HOURS))};
  const std::array<db::PgParam, 3> key_params{
      db::PgParam::text(SUBMISSION_CALLER_SERVICE), db::PgParam::text(rpc_name),
      db::PgParam::text(idempotency_key)};
  auto pruned = tx.exec_params(
      "DELETE FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at <= now()",
      key_params);
  if (!pruned.has_value()) {
    return std::unexpected(pruned.error());
  }
  auto inserted = tx.exec_params(
      "INSERT INTO idempotency_keys ("
      "  caller_service, rpc_name, idempotency_key, response_ref, expires_at"
      ") VALUES ($1, $2, $3, $4, now() + make_interval(hours => $5::int))",
      params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  return {};
}

auto validate_archive_ref(const cms::judge::wire::ObjectRef& ref) -> Result<void> {
  if (ref.key.empty()) {
    if (!ref.bucket.empty() || !ref.sha256_hex.empty() || ref.size_bytes != 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "empty task_archive_ref must have no bucket, digest, or size"));
    }
    return {};
  }
  if (ref.bucket.empty() || ref.size_bytes <= 0 ||
      static_cast<std::uint64_t>(ref.size_bytes) >
          static_cast<std::uint64_t>(cms::judge::nsjail::MAX_ARCHIVE_BUNDLE_BYTES)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_archive_ref has an invalid bucket or size"));
  }
  if (ref.sha256_hex.size() != 64 ||
      std::all_of(ref.sha256_hex.begin(), ref.sha256_hex.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
      }) == false) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_archive_ref sha256_hex must be 64 lowercase hex"));
  }
  return {};
}

auto validate_grading(const GradingInputs& grading) -> Result<void> {
  if (grading.task_kind == cms::judge::wire::TaskKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_kind is unspecified"));
  }
  if (grading.checker_kind == cms::judge::wire::CheckerKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "checker_kind is unspecified"));
  }
  if (grading.time_limit_ms <= 0 || grading.time_limit_ms > 600'000) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "time_limit_ms must be in (0, 600000]"));
  }
  if (grading.memory_used_limit_mb <= 0 || grading.memory_used_limit_mb > 1'048'576) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "memory_used_limit_mb must be in (0, 1048576]"));
  }
  if (grading.memory_reserved_limit_mb < grading.memory_used_limit_mb ||
      grading.memory_reserved_limit_mb > 1'048'576) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "memory_reserved_limit_mb must be >= used limit and <= 1048576"));
  }
  if (grading.compile_time_limit_ms <= 0 || grading.compile_time_limit_ms > 600'000) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "compile_time_limit_ms must be in (0, 600000]"));
  }
  if (grading.compile_memory_limit_mb <= 0 || grading.compile_memory_limit_mb > 1'048'576) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "compile_memory_limit_mb must be in (0, 1048576]"));
  }
  if (grading.output_limit_bytes <= 0 || grading.output_limit_bytes > 1024LL * 1024 * 1024) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "output_limit_bytes must be in (0, 1 GiB]"));
  }
  if (grading.max_binary_bytes <= 0 || grading.max_binary_bytes > 1024LL * 1024 * 1024) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "max_binary_bytes must be in (0, 1 GiB]"));
  }
  return validate_archive_ref(grading.task_archive_ref);
}

auto validate_create_input(const CreateSubmissionInput& input) -> Result<void> {
  if (auto valid = validate_idempotency_key(input.idempotency_key); !valid.has_value()) {
    return valid;
  }
  if (!is_uuid_text(input.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "principal_id must be a UUID"));
  }
  if (input.task_ref.task_id.empty() || input.task_ref.task_id.size() > MAX_TASK_ID_BYTES ||
      has_nul(input.task_ref.task_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_id is malformed"));
  }
  if (input.task_ref.task_version <= 0 || input.task_ref.task_version > MAX_TASK_VERSION) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_version is out of range"));
  }
  if (auto valid = validate_uuid_or_empty(input.classroom_id, "classroom_id"); !valid.has_value()) {
    return valid;
  }
  if (auto valid = validate_uuid_or_empty(input.assignment_id, "assignment_id"); !valid.has_value()) {
    return valid;
  }
  if (!input.assignment_id.empty() && input.classroom_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assignment_id requires classroom_id"));
  }
  if (input.language == cms::judge::wire::LanguageId::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "language is unspecified"));
  }
  if (auto valid = validate_source_size(input.source_bytes.size()); !valid.has_value()) {
    return valid;
  }
  if (auto valid = validate_wire_metadata(input.request_id, input.traceparent); !valid.has_value()) {
    return valid;
  }
  return validate_grading(input.grading);
}

auto parse_grading_from_row(const db::PgResult& result, int row, int offset)
    -> Result<GradingInputs> {
  auto task_kind = cms::judge::wire::parse_task_kind_token(result.text(row, offset));
  auto checker_kind = cms::judge::wire::parse_checker_kind_token(result.text(row, offset + 1));
  auto archive_size = parse_int64_text(result.text(row, offset + 5));
  auto time_limit = parse_int32_text(result.text(row, offset + 6));
  auto memory_used = parse_int32_text(result.text(row, offset + 7));
  auto memory_reserved = parse_int32_text(result.text(row, offset + 8));
  auto compile_time = parse_int32_text(result.text(row, offset + 9));
  auto compile_memory = parse_int32_text(result.text(row, offset + 10));
  auto output_limit = parse_int64_text(result.text(row, offset + 11));
  auto max_binary = parse_int64_text(result.text(row, offset + 12));
  if (!task_kind.has_value() || !checker_kind.has_value() || !archive_size.has_value() ||
      !time_limit.has_value() || !memory_used.has_value() || !memory_reserved.has_value() ||
      !compile_time.has_value() || !compile_memory.has_value() || !output_limit.has_value() ||
      !max_binary.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed submissions grading columns"));
  }
  return GradingInputs{
      .task_kind = *task_kind,
      .checker_kind = *checker_kind,
      .task_archive_ref = cms::judge::wire::ObjectRef{
          .bucket = std::string{result.text(row, offset + 2)},
          .key = std::string{result.text(row, offset + 3)},
          .sha256_hex = std::string{result.text(row, offset + 4)},
          .size_bytes = *archive_size,
      },
      .time_limit_ms = *time_limit,
      .memory_used_limit_mb = *memory_used,
      .memory_reserved_limit_mb = *memory_reserved,
      .compile_time_limit_ms = *compile_time,
      .compile_memory_limit_mb = *compile_memory,
      .output_limit_bytes = *output_limit,
      .max_binary_bytes = *max_binary,
  };
}

auto parse_submission_row(const db::PgResult& result, int row) -> Result<SubmissionRecord> {
  auto record = SubmissionRecord{};
  record.id = std::string{result.text(row, 0)};
  record.principal_id = std::string{result.text(row, 1)};
  record.task_id = std::string{result.text(row, 2)};
  auto version = parse_int32_text(result.text(row, 3));
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  record.task_version = *version;
  record.classroom_id = result.is_null(row, 4) ? std::string{} : std::string{result.text(row, 4)};
  record.assignment_id = result.is_null(row, 5) ? std::string{} : std::string{result.text(row, 5)};
  record.language = std::string{result.text(row, 6)};
  record.source_bucket = std::string{result.text(row, 7)};
  record.source_key = std::string{result.text(row, 8)};
  record.source_sha256 = std::string{result.text(row, 9)};
  auto size = parse_int64_text(result.text(row, 10));
  if (!size.has_value()) {
    return std::unexpected(size.error());
  }
  record.source_size_bytes = *size;
  record.in_olympiad_window = is_true_text(result.text(row, 11));
  if (!result.is_null(row, 12)) {
    record.active_run_id = std::string{result.text(row, 12)};
  }
  record.submitted_at = std::string{result.text(row, 13)};
  auto grading = parse_grading_from_row(result, row, 14);
  if (!grading.has_value()) {
    return std::unexpected(grading.error());
  }
  record.grading = std::move(*grading);
  return record;
}

constexpr std::string_view SUBMISSION_COLUMNS =
    "id::text, principal_id::text, task_id, task_version::text,"
    " COALESCE(classroom_id::text, ''), COALESCE(assignment_id::text, ''),"
    " language, source_bucket, source_key, source_sha256, source_size_bytes::text,"
    " in_olympiad_window::text, active_run_id::text, submitted_at::text,"
    " task_kind, checker_kind, task_archive_bucket, task_archive_key,"
    " task_archive_sha256, task_archive_size_bytes::text, time_limit_ms::text,"
    " memory_used_limit_mb::text, memory_reserved_limit_mb::text,"
    " compile_time_limit_ms::text, compile_memory_limit_mb::text,"
    " output_limit_bytes::text, max_binary_bytes::text";

auto parse_run_row(const db::PgResult& result, int row) -> Result<SubmissionRunRecord> {
  auto run = SubmissionRunRecord{};
  run.id = std::string{result.text(row, 0)};
  run.submission_id = std::string{result.text(row, 1)};
  auto number = parse_int32_text(result.text(row, 2));
  auto version = parse_int32_text(result.text(row, 4));
  auto total = parse_double_text(result.text(row, 8));
  auto max = parse_double_text(result.text(row, 9));
  auto max_time = parse_int32_text(result.text(row, 10));
  auto max_memory = parse_int32_text(result.text(row, 11));
  if (!number.has_value() || !version.has_value() || !total.has_value() || !max.has_value() ||
      !max_time.has_value() || !max_memory.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed submission_runs row"));
  }
  run.run_number = *number;
  run.target_task_id = std::string{result.text(row, 3)};
  run.target_task_version = *version;
  run.reason = std::string{result.text(row, 5)};
  run.status = std::string{result.text(row, 6)};
  if (!result.is_null(row, 7)) {
    run.verdict = std::string{result.text(row, 7)};
  }
  run.total_score = *total;
  run.max_score = *max;
  run.max_time_ms = *max_time;
  run.max_memory_kb = *max_memory;
  run.compiler_output = std::string{result.text(row, 12)};
  run.sandbox_profile_version = std::string{result.text(row, 13)};
  run.created_at = std::string{result.text(row, 14)};
  if (!result.is_null(row, 15)) {
    run.finished_at = std::string{result.text(row, 15)};
  }
  return run;
}

constexpr std::string_view RUN_COLUMNS =
    "id::text, submission_id::text, run_number::text, target_task_id,"
    " target_task_version::text, reason, status, verdict, total_score::text,"
    " max_score::text, max_time_ms::text, max_memory_kb::text, compiler_output,"
    " sandbox_profile_version, created_at::text, finished_at::text";

auto format_uuid_array(const std::vector<std::string>& ids) -> std::string {
  auto out = std::string{"{"};
  for (std::size_t index = 0; index < ids.size(); ++index) {
    if (index > 0) {
      out.push_back(',');
    }
    out += ids[index];
  }
  out.push_back('}');
  return out;
}

auto load_runs_for(db::PgTransaction& tx, const std::vector<std::string>& submission_ids)
    -> Result<std::map<std::string, std::vector<SubmissionRunRecord>>> {
  auto grouped = std::map<std::string, std::vector<SubmissionRunRecord>>{};
  if (submission_ids.empty()) {
    return grouped;
  }
  const std::array<db::PgParam, 1> params{
      db::PgParam::text(format_uuid_array(submission_ids))};
  auto result = tx.exec_params(
      std::string{"SELECT "} + std::string{RUN_COLUMNS} +
          " FROM submission_runs WHERE submission_id = ANY($1::uuid[])"
          " ORDER BY submission_id, run_number ASC",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  for (int row = 0; row < result->row_count(); ++row) {
    auto run = parse_run_row(*result, row);
    if (!run.has_value()) {
      return std::unexpected(run.error());
    }
    grouped[run->submission_id].push_back(std::move(*run));
  }
  return grouped;
}

auto load_detail(db::PgTransaction& tx, std::string_view submission_id)
    -> Result<SubmissionDetail> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(submission_id)};
  auto result = tx.exec_params(
      std::string{"SELECT "} + std::string{SUBMISSION_COLUMNS} +
          " FROM submissions WHERE id = $1::uuid",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission not found"));
  }
  auto record = parse_submission_row(*result, 0);
  if (!record.has_value()) {
    return std::unexpected(record.error());
  }
  auto runs = load_runs_for(tx, {record->id});
  if (!runs.has_value()) {
    return std::unexpected(runs.error());
  }
  auto detail = SubmissionDetail{.submission = std::move(*record), .runs = {}};
  const auto found = runs->find(detail.submission.id);
  if (found != runs->end()) {
    detail.runs = std::move(found->second);
  }
  return detail;
}

auto policy_from_row(const db::PgResult& result, int row) -> Result<ScoringPolicy> {
  auto mode = parse_scoring_mode(result.text(row, 0));
  if (!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  auto weights = parse_subtask_weights_json(result.text(row, 3));
  if (!weights.has_value()) {
    return std::unexpected(weights.error());
  }
  return ScoringPolicy{
      .mode = *mode,
      .fail_fast_subtask = is_true_text(result.text(row, 1)),
      .expose_full_test_diagnostics = is_true_text(result.text(row, 2)),
      .subtask_weights = std::move(*weights),
  };
}

auto resolve_policy_in_tx(db::PgTransaction& tx, std::string_view task_id,
                          std::string_view classroom_id, std::string_view assignment_id)
    -> Result<ScoringPolicy> {
  const std::array<db::PgParam, 3> params{db::PgParam::text(assignment_id),
                                          db::PgParam::text(classroom_id),
                                          db::PgParam::text(task_id)};
  auto result = tx.exec_params(
      "SELECT scoring_mode, fail_fast_subtask::text, expose_full_test_diagnostics::text,"
      " subtask_weights_json::text"
      " FROM task_scoring_policies"
      " WHERE (scope_kind = 'assignment' AND scope_id = $1)"
      "    OR (scope_kind = 'classroom' AND scope_id = $2)"
      "    OR (scope_kind = 'task' AND scope_id = $3)"
      " ORDER BY CASE scope_kind WHEN 'assignment' THEN 0 WHEN 'classroom' THEN 1 ELSE 2 END"
      " LIMIT 1",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return ScoringPolicy{};
  }
  return policy_from_row(*result, 0);
}

auto current_epoch_ms(db::PgTransaction& tx) -> Result<std::int64_t> {
  auto result = tx.exec_params("SELECT (EXTRACT(EPOCH FROM now()) * 1000)::bigint::text",
                               std::span<const db::PgParam>{});
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "clock query returned no row"));
  }
  return parse_int64_text(result->text(0, 0));
}

auto build_judge_job(std::string_view job_id, std::string_view submission_id,
                     std::string_view run_id, const cms::judge::wire::TaskVersionRef& task_ref,
                     const GradingInputs& grading, cms::judge::wire::LanguageId language,
                     const cms::judge::wire::ObjectRef& source_ref, const ScoringPolicy& policy,
                     std::string_view request_id, std::string_view traceparent,
                     std::int64_t now_ms) -> cms::judge::wire::JudgeJob {
  return cms::judge::wire::JudgeJob{
      .job_id = std::string{job_id},
      .job_kind = cms::judge::wire::JudgeJobKind::submission,
      .submission_id = std::string{submission_id},
      .run_id = std::string{run_id},
      .task_ref = task_ref,
      .task_kind = grading.task_kind,
      .checker_kind = grading.checker_kind,
      .language = language,
      .source_ref = source_ref,
      .task_archive_ref = grading.task_archive_ref,
      .time_limit_ms = grading.time_limit_ms,
      .memory_used_limit_mb = grading.memory_used_limit_mb,
      .memory_reserved_limit_mb = grading.memory_reserved_limit_mb,
      .compile_time_limit_ms = grading.compile_time_limit_ms,
      .compile_memory_limit_mb = grading.compile_memory_limit_mb,
      .output_limit_bytes = grading.output_limit_bytes,
      .max_binary_bytes = grading.max_binary_bytes,
      .fail_fast_subtask = policy.fail_fast_subtask,
      .scoring_mode = policy.mode,
      .request_id = std::string{request_id},
      .traceparent = std::string{traceparent},
      .enqueued_at_epoch_ms = now_ms,
  };
}

auto enqueue_judge_job(db::PgTransaction& tx, const cms::judge::wire::JudgeJob& job,
                       std::string_view request_id, std::string_view traceparent)
    -> Result<std::string> {
  auto subject = cms::judge::wire::build_judge_job_subject(job.job_kind);
  if (!subject.has_value()) {
    return std::unexpected(subject.error());
  }
  db::OutboxRecord record;
  record.aggregate_type = "judge_job";
  record.aggregate_id = job.job_id;
  record.subject = *subject;
  record.payload_proto_type = std::string{cms::judge::wire::JUDGE_JOB_PROTO_TYPE};
  record.payload_bytes = cms::judge::wire::encode_judge_job(job);
  record.request_id = std::string{request_id};
  record.traceparent = std::string{traceparent};
  return db::OutboxStore::enqueue(tx, record);
}

auto enqueue_source_delete(db::PgTransaction& tx, std::string_view submission_id,
                           std::string_view principal_id, const cms::judge::wire::ObjectRef& ref,
                           std::string_view request_id, std::string_view traceparent)
    -> Result<std::string> {
  auto payload = encode_submission_source_delete_event(submission_id, principal_id, ref,
                                                       request_id);
  if (!payload.has_value()) {
    return std::unexpected(payload.error());
  }
  db::OutboxRecord record;
  record.aggregate_type = "submission_source";
  record.aggregate_id = std::string{submission_id};
  record.subject = std::string{SOURCE_DELETE_SUBJECT};
  record.payload_proto_type = "cms.v1.SubmissionSourceDeleteEvent";
  record.payload_bytes = *payload;
  record.request_id = std::string{request_id};
  record.traceparent = std::string{traceparent};
  return db::OutboxStore::enqueue(tx, record);
}

auto create_fingerprint(const CreateSubmissionInput& input) -> std::string {
  const auto language = cms::judge::wire::language_token(input.language);
  const auto& grading = input.grading;
  const auto& archive = grading.task_archive_ref;
  const std::array<std::string, 22> fields{
      input.principal_id,
      input.task_ref.task_id,
      std::to_string(input.task_ref.task_version),
      input.classroom_id,
      input.assignment_id,
      std::string{language},
      sha256_hex(input.source_bytes),
      std::to_string(input.source_bytes.size()),
      input.in_olympiad_window ? "1" : "0",
      std::to_string(static_cast<int>(grading.task_kind)),
      std::to_string(static_cast<int>(grading.checker_kind)),
      archive.bucket,
      archive.key,
      archive.sha256_hex,
      std::to_string(archive.size_bytes),
      std::to_string(grading.time_limit_ms),
      std::to_string(grading.memory_used_limit_mb),
      std::to_string(grading.memory_reserved_limit_mb),
      std::to_string(grading.compile_time_limit_ms),
      std::to_string(grading.compile_memory_limit_mb),
      std::to_string(grading.output_limit_bytes),
      std::to_string(grading.max_binary_bytes),
  };
  auto views = std::vector<std::string_view>{};
  views.reserve(fields.size());
  for (const auto& field : fields) {
    views.push_back(field);
  }
  return fingerprint_fields(views);
}

auto replay_create_result(db::PgTransaction& tx, std::string_view run_id)
    -> Result<CreateSubmissionResult> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
  auto result = tx.exec_params(
      "SELECT r.id::text, r.submission_id::text, r.status,"
      " s.in_olympiad_window::text, s.submitted_at::text"
      " FROM submission_runs r JOIN submissions s ON s.id = r.submission_id"
      " WHERE r.id = $1::uuid",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "idempotent submission run not found"));
  }
  auto status = parse_submission_status(result->text(0, 2));
  if (!status.has_value()) {
    return std::unexpected(status.error());
  }
  return CreateSubmissionResult{
      .submission_id = std::string{result->text(0, 1)},
      .run_id = std::string{result->text(0, 0)},
      .job_id = std::string{result->text(0, 0)},
      .outbox_event_id = {},
      .status = *status,
      .in_olympiad_window = is_true_text(result->text(0, 3)),
      .submitted_at = std::string{result->text(0, 4)},
  };
}

struct RunContext {
  std::string submission_id;
  std::string status;
  std::optional<std::string> active_run_id;
  std::string principal_id;
  std::string task_id;
  std::int32_t task_version{0};
  std::string classroom_id;
  std::string assignment_id;
  bool in_olympiad_window{false};
};

auto load_run_context(db::PgTransaction& tx, std::string_view run_id) -> Result<RunContext> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
  auto locked = tx.exec_params(
      "SELECT r.submission_id::text, r.status, s.active_run_id::text, s.principal_id::text,"
      " r.target_task_id, r.target_task_version::text, COALESCE(s.classroom_id::text, ''),"
      " COALESCE(s.assignment_id::text, ''), s.in_olympiad_window::text"
      " FROM submission_runs r JOIN submissions s ON s.id = r.submission_id"
      " WHERE r.id = $1::uuid FOR UPDATE OF r",
      params);
  if (!locked.has_value()) {
    return std::unexpected(locked.error());
  }
  if (locked->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission run not found"));
  }
  auto version = parse_int32_text(locked->text(0, 5));
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  auto context = RunContext{
      .submission_id = std::string{locked->text(0, 0)},
      .status = std::string{locked->text(0, 1)},
      .active_run_id = std::nullopt,
      .principal_id = std::string{locked->text(0, 3)},
      .task_id = std::string{locked->text(0, 4)},
      .task_version = *version,
      .classroom_id = std::string{locked->text(0, 6)},
      .assignment_id = std::string{locked->text(0, 7)},
      .in_olympiad_window = is_true_text(locked->text(0, 8)),
  };
  if (!locked->is_null(0, 2)) {
    context.active_run_id = std::string{locked->text(0, 2)};
  }
  return context;
}

auto is_terminal_status(std::string_view status) noexcept -> bool {
  return status == "finished" || status == "system_failed";
}

auto enqueue_graded_event(db::PgTransaction& tx, const RunContext& context,
                          const cms::judge::wire::JudgeEvent& event,
                          cms::judge::wire::Verdict verdict, double total_score,
                          double max_score, std::int64_t finished_ms,
                          std::string_view request_id, std::string_view traceparent)
    -> Result<void> {
  const auto graded = cms::judge::wire::SubmissionGradedEvent{
      .submission_id = context.submission_id,
      .run_id = event.run_id,
      .principal_id = context.principal_id,
      .task_ref = cms::judge::wire::TaskVersionRef{.task_id = context.task_id,
                                                   .task_version = context.task_version},
      .classroom_id = context.classroom_id,
      .assignment_id = context.assignment_id,
      .in_olympiad_window = context.in_olympiad_window,
      .verdict = verdict,
      .total_score = total_score,
      .max_score = max_score,
      .finished_at_epoch_ms = finished_ms,
  };
  db::OutboxRecord record;
  record.aggregate_type = "submission";
  record.aggregate_id = context.submission_id;
  record.subject = std::string{cms::judge::wire::SUBMISSION_GRADED_SUBJECT};
  record.payload_proto_type = std::string{cms::judge::wire::SUBMISSION_GRADED_PROTO_TYPE};
  record.payload_bytes = cms::judge::wire::encode_submission_graded_event(graded);
  record.request_id = std::string{request_id.empty() ? event.request_id : request_id};
  record.traceparent = std::string{traceparent.empty() ? event.traceparent : traceparent};
  auto outbox_id = db::OutboxStore::enqueue(tx, record);
  if (!outbox_id.has_value()) {
    return std::unexpected(outbox_id.error());
  }
  return {};
}

auto should_store_message(db::PgTransaction& tx, std::string_view run_id,
                          std::int32_t subtask_position, cms::judge::wire::Verdict verdict,
                          bool expose_full_diagnostics) -> Result<bool> {
  if (expose_full_diagnostics) {
    return true;
  }
  if (verdict == cms::judge::wire::Verdict::ok ||
      verdict == cms::judge::wire::Verdict::partially_correct) {
    return false;
  }
  const std::array<db::PgParam, 2> params{db::PgParam::text(run_id),
                                          db::PgParam::int32(subtask_position)};
  auto result = tx.exec_params(
      "SELECT count(*)::text FROM testcase_results"
      " WHERE run_id = $1::uuid AND subtask_position = $2::int"
      "   AND verdict NOT IN ('ok', 'partially_correct')",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  auto count = parse_int64_text(result->text(0, 0));
  if (!count.has_value()) {
    return std::unexpected(count.error());
  }
  return *count == 0;
}

auto apply_test_event(db::PgTransaction& tx, const cms::judge::wire::JudgeEvent& event,
                      std::string_view run_id, const ScoringPolicy& policy) -> Result<bool> {
  auto verdict = cms::judge::wire::verdict_token(event.verdict);
  if (verdict.empty() || event.subtask_position < 0 || event.test_ordinal <= 0 ||
      event.time_ms < 0 || event.memory_kb < 0 || !std::isfinite(event.score_fraction) ||
      event.score_fraction < 0.0 || event.score_fraction > 1.0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed test_finished event"));
  }
  auto subtask = tx.exec_params(
      "INSERT INTO subtask_results ("
      "  run_id, subtask_position, earned_points, max_points, aggregate_verdict, short_circuited"
      ") VALUES ($1::uuid, $2::int, 0.0, 0.0, $3, false)"
      " ON CONFLICT (run_id, subtask_position) DO NOTHING",
      std::array<db::PgParam, 3>{db::PgParam::text(run_id),
                                 db::PgParam::int32(event.subtask_position),
                                 db::PgParam::text(verdict)});
  if (!subtask.has_value()) {
    return std::unexpected(subtask.error());
  }
  auto keep_message = should_store_message(tx, run_id, event.subtask_position, event.verdict,
                                           policy.expose_full_test_diagnostics);
  if (!keep_message.has_value()) {
    return std::unexpected(keep_message.error());
  }
  const auto message = *keep_message
                           ? cms::judge::wire::truncate_utf8(event.message, MAX_CHECKER_MESSAGE_BYTES)
                           : std::string{};
  const std::array<db::PgParam, 8> test_params{
      db::PgParam::text(run_id),
      db::PgParam::int32(event.subtask_position),
      db::PgParam::int32(event.test_ordinal),
      db::PgParam::text(verdict),
      db::PgParam::int32(event.time_ms),
      db::PgParam::int32(event.memory_kb),
      db::PgParam::text(std::to_string(event.score_fraction)),
      db::PgParam::text(message),
  };
  auto test = tx.exec_params(
      "INSERT INTO testcase_results ("
      "  run_id, subtask_position, test_ordinal, verdict, time_ms, memory_kb, score_fraction,"
      "  checker_message"
      ") VALUES ($1::uuid, $2::int, $3::int, $4, $5::int, $6::int, $7::double precision, $8)"
      " ON CONFLICT (run_id, subtask_position, test_ordinal) DO NOTHING",
      test_params);
  if (!test.has_value()) {
    return std::unexpected(test.error());
  }
  const std::array<db::PgParam, 3> update_params{db::PgParam::text(run_id),
                                                 db::PgParam::int32(event.time_ms),
                                                 db::PgParam::int32(event.memory_kb)};
  auto updated = tx.exec_params(
      "UPDATE submission_runs SET"
      "  status = CASE WHEN status IN ('queued', 'compiling') THEN 'running' ELSE status END,"
      "  max_time_ms = GREATEST(max_time_ms, $2::int),"
      "  max_memory_kb = GREATEST(max_memory_kb, $3::int)"
      " WHERE id = $1::uuid"
      "   AND status NOT IN ('finished', 'system_failed')",
      update_params);
  if (!updated.has_value()) {
    return std::unexpected(updated.error());
  }
  return true;
}

auto apply_subtask_event(db::PgTransaction& tx, const cms::judge::wire::JudgeEvent& event,
                         std::string_view run_id) -> Result<bool> {
  const auto verdict = cms::judge::wire::verdict_token(event.verdict);
  if (verdict.empty() || event.subtask_position < 0 || event.total_score < 0.0 ||
      event.max_score < 0.0 || !std::isfinite(event.total_score) ||
      !std::isfinite(event.max_score)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "malformed subtask_finished event"));
  }
  const std::array<db::PgParam, 6> params{
      db::PgParam::text(run_id),
      db::PgParam::int32(event.subtask_position),
      db::PgParam::text(std::to_string(event.total_score)),
      db::PgParam::text(std::to_string(event.max_score)),
      db::PgParam::text(verdict),
      db::PgParam::text(event.short_circuited ? "true" : "false"),
  };
  auto upserted = tx.exec_params(
      "INSERT INTO subtask_results ("
      "  run_id, subtask_position, earned_points, max_points, aggregate_verdict, short_circuited"
      ") VALUES ($1::uuid, $2::int, $3::double precision, $4::double precision, $5, $6::boolean)"
      " ON CONFLICT (run_id, subtask_position) DO UPDATE SET"
      "  earned_points = EXCLUDED.earned_points,"
      "  max_points = EXCLUDED.max_points,"
      "  aggregate_verdict = EXCLUDED.aggregate_verdict,"
      "  short_circuited = EXCLUDED.short_circuited",
      params);
  if (!upserted.has_value()) {
    return std::unexpected(upserted.error());
  }
  return true;
}

struct StoredScoringInputs {
  std::vector<SubtaskSpec> subtasks;
  std::vector<TestCaseResult> results;
};

auto load_scoring_inputs(db::PgTransaction& tx, std::string_view run_id)
    -> Result<StoredScoringInputs> {
  const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
  auto subtask_rows = tx.exec_params(
      "SELECT subtask_position::text, max_points::text"
      " FROM subtask_results WHERE run_id = $1::uuid ORDER BY subtask_position ASC",
      params);
  if (!subtask_rows.has_value()) {
    return std::unexpected(subtask_rows.error());
  }
  auto inputs = StoredScoringInputs{};
  for (int row = 0; row < subtask_rows->row_count(); ++row) {
    auto position = parse_int32_text(subtask_rows->text(row, 0));
    auto max_points = parse_double_text(subtask_rows->text(row, 1));
    if (!position.has_value() || !max_points.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask_results row"));
    }
    inputs.subtasks.push_back(SubtaskSpec{.position = *position,
                                          .max_points = *max_points,
                                          .depends_on_positions = {}});
  }
  auto test_rows = tx.exec_params(
      "SELECT subtask_position::text, test_ordinal::text, verdict, time_ms::text,"
      " memory_kb::text, score_fraction::text, checker_message"
      " FROM testcase_results WHERE run_id = $1::uuid"
      " ORDER BY subtask_position ASC, test_ordinal ASC",
      params);
  if (!test_rows.has_value()) {
    return std::unexpected(test_rows.error());
  }
  for (int row = 0; row < test_rows->row_count(); ++row) {
    auto position = parse_int32_text(test_rows->text(row, 0));
    auto ordinal = parse_int32_text(test_rows->text(row, 1));
    auto verdict = cms::judge::wire::parse_verdict_token(test_rows->text(row, 2));
    auto time_ms = parse_int32_text(test_rows->text(row, 3));
    auto memory_kb = parse_int32_text(test_rows->text(row, 4));
    auto fraction = parse_double_text(test_rows->text(row, 5));
    if (!position.has_value() || !ordinal.has_value() || !verdict.has_value() ||
        !time_ms.has_value() || !memory_kb.has_value() || !fraction.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed testcase_results row"));
    }
    inputs.results.push_back(TestCaseResult{
        .subtask_position = *position,
        .test_ordinal = *ordinal,
        .verdict = *verdict,
        .time_ms = *time_ms,
        .memory_kb = *memory_kb,
        .score_fraction = *fraction,
        .checker_message = std::string{test_rows->text(row, 6)},
    });
  }
  return inputs;
}

auto load_prior_run_scores(db::PgTransaction& tx, std::string_view submission_id,
                           std::string_view current_run_id) -> Result<std::vector<RunScore>> {
  const std::array<db::PgParam, 2> params{db::PgParam::text(submission_id),
                                          db::PgParam::text(current_run_id)};
  auto result = tx.exec_params(
      "SELECT total_score::text, max_score::text, verdict"
      " FROM submission_runs"
      " WHERE submission_id = $1::uuid AND id <> $2::uuid AND status = 'finished'"
      " ORDER BY run_number ASC",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  auto runs = std::vector<RunScore>{};
  for (int row = 0; row < result->row_count(); ++row) {
    auto total = parse_double_text(result->text(row, 0));
    auto max = parse_double_text(result->text(row, 1));
    if (!total.has_value() || !max.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed prior run scores"));
    }
    auto verdict = cms::judge::wire::Verdict::unspecified;
    if (!result->is_null(row, 2)) {
      auto parsed = cms::judge::wire::parse_verdict_token(result->text(row, 2));
      if (!parsed.has_value()) {
        return std::unexpected(parsed.error());
      }
      verdict = *parsed;
    }
    runs.push_back(RunScore{
        .subtasks = {},
        .total_score = *total,
        .max_score = *max,
        .verdict = verdict,
    });
  }
  return runs;
}

auto compute_run_score(db::PgTransaction& tx, const RunContext& context, std::string_view run_id,
                       const ScoringPolicy& policy, const cms::judge::wire::JudgeEvent& event)
    -> Result<RunScore> {
  auto inputs = load_scoring_inputs(tx, run_id);
  if (!inputs.has_value()) {
    return std::unexpected(inputs.error());
  }
  auto computed = RunScore{};
  if (inputs->subtasks.empty()) {
    if (event.verdict == cms::judge::wire::Verdict::unspecified) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "run_finished has no verdict and no subtask rows"));
    }
    computed = RunScore{
        .subtasks = {},
        .total_score = 0.0,
        .max_score = event.max_score,
        .verdict = event.verdict,
    };
    if (policy.mode != cms::judge::wire::ScoringMode::binary ||
        event.verdict == cms::judge::wire::Verdict::ok) {
      computed.total_score = event.verdict == cms::judge::wire::Verdict::ok ? event.max_score : 0.0;
    }
  } else {
    auto scored = score_run(policy, inputs->subtasks, inputs->results);
    if (!scored.has_value()) {
      return std::unexpected(scored.error());
    }
    computed = std::move(*scored);
  }
  if (policy.mode == cms::judge::wire::ScoringMode::best_per_subtask) {
    return computed;
  }
  auto prior = load_prior_run_scores(tx, context.submission_id, run_id);
  if (!prior.has_value()) {
    return std::unexpected(prior.error());
  }
  prior->push_back(computed);
  auto effective = apply_mode_to_runs(policy, *prior);
  if (!effective.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "no run scores to apply policy to"));
  }
  return *effective;
}

}  // namespace

SubmissionStore::SubmissionStore(db::PgPool& pool, SourceObjectStore& object_store) noexcept
    : pool_(&pool), object_store_(&object_store) {}

auto SubmissionStore::create_submission(const cms::authz::ActorContext& actor,
                                        const CreateSubmissionInput& input)
    -> Result<CreateSubmissionResult> {
  const auto own_scoped = is_own_scoped_kind(actor.kind);
  const auto required_capability = own_scoped
                                       ? cms::authz::Capability::submission_read
                                       : cms::authz::Capability::submission_grade;
  if (auto permitted = require_capability(
          actor, required_capability,
          own_scoped
              ? "submission:read is required to create a submission"
              : "submission:grade is required to create a submission");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true,
                                    "actor kind may not create submissions");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (own_scoped && actor.principal_id != input.principal_id) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor may create only their own submission"));
  }
  if (auto valid = validate_create_input(input); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  const auto fingerprint = create_fingerprint(input);
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto lock = tx->acquire_advisory_xact_lock(
      fnv1a("submission:CreateSubmission:" + input.idempotency_key));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }
  auto replay = check_idempotency(*tx, "CreateSubmission", input.idempotency_key, fingerprint);
  if (!replay.has_value()) {
    return std::unexpected(replay.error());
  }
  if (replay->has_value()) {
    auto result = replay_create_result(*tx, **replay);
    if (!result.has_value()) {
      return std::unexpected(result.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return result;
  }
  auto submission_id = new_uuid();
  auto run_id = new_uuid();
  if (!submission_id.has_value() || !run_id.has_value()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "UUID generation failed"));
  }
  const auto source_sha = sha256_hex(input.source_bytes);
  const auto source_key = "submissions/" + *submission_id + "/source";
  auto stored = object_store_->write_source(SUBMISSION_SOURCE_BUCKET, source_key,
                                            input.source_bytes, source_sha);
  if (!stored.has_value()) {
    return std::unexpected(stored.error());
  }
  const auto language = std::string{cms::judge::wire::language_token(input.language)};
  const auto& grading = input.grading;
  const auto submitted_ms = current_epoch_ms(*tx);
  if (!submitted_ms.has_value()) {
    return std::unexpected(submitted_ms.error());
  }
  const std::array<db::PgParam, 25> insert_params{
      db::PgParam::text(*submission_id),
      db::PgParam::text(input.principal_id),
      db::PgParam::text(input.task_ref.task_id),
      db::PgParam::int32(input.task_ref.task_version),
      input.classroom_id.empty() ? db::PgParam::null() : db::PgParam::text(input.classroom_id),
      input.assignment_id.empty() ? db::PgParam::null() : db::PgParam::text(input.assignment_id),
      db::PgParam::text(language),
      db::PgParam::text(SUBMISSION_SOURCE_BUCKET),
      db::PgParam::text(source_key),
      db::PgParam::text(source_sha),
      db::PgParam::int64(static_cast<std::int64_t>(input.source_bytes.size())),
      db::PgParam::text(input.in_olympiad_window ? "true" : "false"),
      db::PgParam::text(cms::judge::wire::task_kind_token(grading.task_kind)),
      db::PgParam::text(cms::judge::wire::checker_kind_token(grading.checker_kind)),
      db::PgParam::text(grading.task_archive_ref.bucket),
      db::PgParam::text(grading.task_archive_ref.key),
      db::PgParam::text(grading.task_archive_ref.sha256_hex),
      db::PgParam::int64(grading.task_archive_ref.size_bytes),
      db::PgParam::int32(grading.time_limit_ms),
      db::PgParam::int32(grading.memory_used_limit_mb),
      db::PgParam::int32(grading.memory_reserved_limit_mb),
      db::PgParam::int32(grading.compile_time_limit_ms),
      db::PgParam::int32(grading.compile_memory_limit_mb),
      db::PgParam::int64(grading.output_limit_bytes),
      db::PgParam::int64(grading.max_binary_bytes),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO submissions ("
      "  id, principal_id, task_id, task_version, classroom_id, assignment_id, language,"
      "  source_bucket, source_key, source_sha256, source_size_bytes, in_olympiad_window,"
      "  task_kind, checker_kind, task_archive_bucket, task_archive_key, task_archive_sha256,"
      "  task_archive_size_bytes, time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb,"
      "  compile_time_limit_ms, compile_memory_limit_mb, output_limit_bytes, max_binary_bytes,"
      "  active_run_id, submitted_at"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3, $4::int, $5::uuid, $6::uuid, $7, $8, $9, $10, $11::bigint,"
      "  $12::boolean, $13, $14, $15, $16, $17, $18::bigint, $19::int, $20::int, $21::int,"
      "  $22::int, $23::int, $24::bigint, $25::bigint, NULL, now()"
      ") RETURNING submitted_at::text",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const auto submitted_at_text = std::string{inserted->text(0, 0)};
  const std::array<db::PgParam, 5> run_params{
      db::PgParam::text(*run_id),
      db::PgParam::text(*submission_id),
      db::PgParam::text(input.task_ref.task_id),
      db::PgParam::int32(input.task_ref.task_version),
      db::PgParam::text("initial"),
  };
  auto run_inserted = tx->exec_params(
      "INSERT INTO submission_runs ("
      "  id, submission_id, run_number, target_task_id, target_task_version, reason, status"
      ") VALUES ($1::uuid, $2::uuid, 1, $3, $4::int, $5, 'queued')",
      run_params);
  if (!run_inserted.has_value()) {
    return std::unexpected(run_inserted.error());
  }
  const std::array<db::PgParam, 2> activate_params{db::PgParam::text(*submission_id),
                                                   db::PgParam::text(*run_id)};
  auto activated = tx->exec_params(
      "UPDATE submissions SET active_run_id = $2::uuid WHERE id = $1::uuid", activate_params);
  if (!activated.has_value()) {
    return std::unexpected(activated.error());
  }
  auto policy = resolve_policy_in_tx(*tx, input.task_ref.task_id, input.classroom_id,
                                     input.assignment_id);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  const auto source_ref = cms::judge::wire::ObjectRef{
      .bucket = std::string{SUBMISSION_SOURCE_BUCKET},
      .key = source_key,
      .sha256_hex = source_sha,
      .size_bytes = static_cast<std::int64_t>(input.source_bytes.size()),
  };
  const auto job = build_judge_job(*run_id, *submission_id, *run_id, input.task_ref, grading,
                                   input.language, source_ref, *policy, input.request_id,
                                   input.traceparent, *submitted_ms);
  auto outbox_id = enqueue_judge_job(*tx, job, input.request_id, input.traceparent);
  if (!outbox_id.has_value()) {
    return std::unexpected(outbox_id.error());
  }
  auto recorded = record_idempotency(*tx, "CreateSubmission", input.idempotency_key, fingerprint,
                                     *run_id);
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return CreateSubmissionResult{
      .submission_id = *submission_id,
      .run_id = *run_id,
      .job_id = *run_id,
      .outbox_event_id = *outbox_id,
      .status = SubmissionStatus::queued,
      .in_olympiad_window = input.in_olympiad_window,
      .submitted_at = submitted_at_text,
  };
}

auto SubmissionStore::get_submission(const cms::authz::ActorContext& actor,
                                     std::string_view submission_id) -> Result<SubmissionDetail> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_read,
                                          "submission:read is required to read a submission");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true, "actor kind may not read submissions");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (!is_uuid_text(submission_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "submission_id must be a UUID"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto detail = load_detail(*tx, submission_id);
  if (!detail.has_value()) {
    return std::unexpected(detail.error());
  }
  if (is_own_scoped_kind(actor.kind) &&
      detail->submission.principal_id != actor.principal_id) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor may read only their own submission"));
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return detail;
}

auto SubmissionStore::list_submissions(const cms::authz::ActorContext& actor,
                                       const ListSubmissionsFilter& filter)
    -> Result<ListSubmissionsResult> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_read,
                                          "submission:read is required to list submissions");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true, "actor kind may not list submissions");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  auto effective_principal = filter.principal_id;
  if (is_own_scoped_kind(actor.kind)) {
    if (!effective_principal.empty() && effective_principal != actor.principal_id) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "actor may list only their own submissions"));
    }
    effective_principal = actor.principal_id;
  }
  if (!effective_principal.empty() && !is_uuid_text(effective_principal)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "principal_id must be a UUID"));
  }
  if (!filter.classroom_id.empty() && !is_uuid_text(filter.classroom_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "classroom_id must be a UUID"));
  }
  if (!filter.assignment_id.empty() && !is_uuid_text(filter.assignment_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "assignment_id must be a UUID"));
  }
  auto page_size = filter.page_size <= 0 ? DEFAULT_PAGE_SIZE : filter.page_size;
  if (page_size > MAX_PAGE_SIZE) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "page_size exceeds 200"));
  }
  auto cursor_timestamp = std::string{};
  auto cursor_id = std::string{};
  if (!filter.page_token.empty()) {
    const auto separator = filter.page_token.find('|');
    if (separator == std::string::npos) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "page_token is malformed"));
    }
    cursor_timestamp = filter.page_token.substr(0, separator);
    cursor_id = filter.page_token.substr(separator + 1U);
    if (cursor_timestamp.empty() || !is_uuid_text(cursor_id) ||
        cursor_timestamp.find_first_not_of("0123456789-:.+ ") != std::string::npos) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "page_token is malformed"));
    }
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto sql = std::string{"SELECT "} + std::string{SUBMISSION_COLUMNS} + " FROM submissions WHERE true";
  auto params = std::vector<db::PgParam>{};
  const auto next_placeholder = [&params]() { return params.size() + 1; };
  if (!effective_principal.empty()) {
    sql += " AND principal_id = $" + std::to_string(next_placeholder()) + "::uuid";
    params.push_back(db::PgParam::text(effective_principal));
  }
  if (!filter.task_id.empty()) {
    sql += " AND task_id = $" + std::to_string(next_placeholder());
    params.push_back(db::PgParam::text(filter.task_id));
  }
  if (!filter.classroom_id.empty()) {
    sql += " AND classroom_id = $" + std::to_string(next_placeholder()) + "::uuid";
    params.push_back(db::PgParam::text(filter.classroom_id));
  }
  if (!filter.assignment_id.empty()) {
    sql += " AND assignment_id = $" + std::to_string(next_placeholder()) + "::uuid";
    params.push_back(db::PgParam::text(filter.assignment_id));
  }
  if (!cursor_timestamp.empty()) {
    const auto ts_index = next_placeholder();
    params.push_back(db::PgParam::text(cursor_timestamp));
    const auto id_index = next_placeholder();
    params.push_back(db::PgParam::text(cursor_id));
    sql += " AND (submitted_at, id) < ($" + std::to_string(ts_index) + "::timestamptz, $" +
           std::to_string(id_index) + "::uuid)";
  }
  const auto limit_index = next_placeholder();
  params.push_back(db::PgParam::int32(page_size + 1));
  sql += " ORDER BY submitted_at DESC, id DESC LIMIT $" + std::to_string(limit_index) + "::int";
  auto result = tx->exec_params(sql, params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  auto page = ListSubmissionsResult{};
  const auto count = result->row_count();
  const auto has_more = count > page_size;
  const auto take = has_more ? page_size : count;
  auto records = std::vector<SubmissionRecord>{};
  records.reserve(static_cast<std::size_t>(take));
  auto ids = std::vector<std::string>{};
  ids.reserve(static_cast<std::size_t>(take));
  for (int row = 0; row < take; ++row) {
    auto record = parse_submission_row(*result, row);
    if (!record.has_value()) {
      return std::unexpected(record.error());
    }
    ids.push_back(record->id);
    records.push_back(std::move(*record));
  }
  auto runs = load_runs_for(*tx, ids);
  if (!runs.has_value()) {
    return std::unexpected(runs.error());
  }
  for (auto& record : records) {
    auto detail = SubmissionDetail{.submission = std::move(record), .runs = {}};
    const auto found = runs->find(detail.submission.id);
    if (found != runs->end()) {
      detail.runs = std::move(found->second);
    }
    page.submissions.push_back(std::move(detail));
  }
  page.has_more = has_more;
  if (has_more && !page.submissions.empty()) {
    const auto& last = page.submissions.back().submission;
    page.next_page_token = last.submitted_at + "|" + last.id;
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return page;
}

auto SubmissionStore::trigger_rejudge(const cms::authz::ActorContext& actor,
                                      const TriggerRejudgeInput& input)
    -> Result<TriggerRejudgeResult> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_grade,
                                          "submission:grade is required to trigger a rejudge");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true, "actor kind may not trigger a rejudge");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto valid = validate_idempotency_key(input.idempotency_key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (!is_uuid_text(input.submission_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "submission_id must be a UUID"));
  }
  if (input.reason.empty() || input.reason.size() > MAX_REASON_BYTES || has_nul(input.reason)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "reason must be 1..512 bytes without NUL"));
  }
  if (!input.target_task_ref.task_id.empty() &&
      (input.target_task_ref.task_id.size() > MAX_TASK_ID_BYTES ||
       has_nul(input.target_task_ref.task_id))) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "target task_id is malformed"));
  }
  if (!input.target_task_ref.task_id.empty() &&
      (input.target_task_ref.task_version <= 0 ||
       input.target_task_ref.task_version > MAX_TASK_VERSION)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "target task_version is out of range"));
  }
  if (auto valid = validate_wire_metadata(input.request_id, input.traceparent); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  const std::array<std::string, 4> fields{
      input.submission_id,
      input.target_task_ref.task_id,
      std::to_string(input.target_task_ref.task_version),
      input.reason,
  };
  const auto fingerprint = fingerprint_strings(fields);
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto lock = tx->acquire_advisory_xact_lock(
      fnv1a("submission:TriggerRejudge:" + input.idempotency_key));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }
  auto replay = check_idempotency(*tx, "TriggerRejudge", input.idempotency_key, fingerprint);
  if (!replay.has_value()) {
    return std::unexpected(replay.error());
  }
  if (replay->has_value()) {
    const std::array<db::PgParam, 1> replay_params{db::PgParam::text(**replay)};
    auto existing = tx->exec_params(
        "SELECT id::text, run_number::text FROM submission_runs WHERE id = $1::uuid",
        replay_params);
    if (!existing.has_value()) {
      return std::unexpected(existing.error());
    }
    if (existing->row_count() == 0) {
      return std::unexpected(Error::make(ErrorCode::internal, "idempotent run no longer exists"));
    }
    auto number = parse_int32_text(existing->text(0, 1));
    if (!number.has_value()) {
      return std::unexpected(number.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return TriggerRejudgeResult{
        .run_id = std::string{existing->text(0, 0)},
        .run_number = *number,
        .job_id = std::string{existing->text(0, 0)},
        .outbox_event_id = {},
    };
  }
  const std::array<db::PgParam, 1> sub_params{db::PgParam::text(input.submission_id)};
  auto sub_res = tx->exec_params(
      std::string{"SELECT "} + std::string{SUBMISSION_COLUMNS} +
          " FROM submissions WHERE id = $1::uuid FOR UPDATE",
      sub_params);
  if (!sub_res.has_value()) {
    return std::unexpected(sub_res.error());
  }
  if (sub_res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission not found"));
  }
  auto submission = parse_submission_row(*sub_res, 0);
  if (!submission.has_value()) {
    return std::unexpected(submission.error());
  }
  if (is_own_scoped_kind(actor.kind) &&
      submission->principal_id != actor.principal_id) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "actor may rejudge only their own submission"));
  }
  const auto task_id = input.target_task_ref.task_id.empty()
                           ? submission->task_id
                           : input.target_task_ref.task_id;
  const auto task_version = input.target_task_ref.task_id.empty()
                                ? submission->task_version
                                : input.target_task_ref.task_version;
  const std::array<db::PgParam, 1> next_params{db::PgParam::text(input.submission_id)};
  auto next_res = tx->exec_params(
      "SELECT (COALESCE(MAX(run_number), 0) + 1)::text FROM submission_runs"
      " WHERE submission_id = $1::uuid",
      next_params);
  if (!next_res.has_value()) {
    return std::unexpected(next_res.error());
  }
  auto run_number = parse_int32_text(next_res->text(0, 0));
  if (!run_number.has_value()) {
    return std::unexpected(run_number.error());
  }
  auto run_id = new_uuid();
  if (!run_id.has_value()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "UUID generation failed"));
  }
  const std::array<db::PgParam, 6> run_params{
      db::PgParam::text(*run_id),
      db::PgParam::text(input.submission_id),
      db::PgParam::int32(*run_number),
      db::PgParam::text(task_id),
      db::PgParam::int32(task_version),
      db::PgParam::text(input.reason),
  };
  auto run_inserted = tx->exec_params(
      "INSERT INTO submission_runs ("
      "  id, submission_id, run_number, target_task_id, target_task_version, reason, status"
      ") VALUES ($1::uuid, $2::uuid, $3::int, $4, $5::int, $6, 'queued')",
      run_params);
  if (!run_inserted.has_value()) {
    return std::unexpected(run_inserted.error());
  }
  const std::array<db::PgParam, 2> activate_params{db::PgParam::text(input.submission_id),
                                                   db::PgParam::text(*run_id)};
  auto activated = tx->exec_params(
      "UPDATE submissions SET active_run_id = $2::uuid WHERE id = $1::uuid", activate_params);
  if (!activated.has_value()) {
    return std::unexpected(activated.error());
  }
  auto language = cms::judge::wire::parse_language_token(submission->language);
  if (!language.has_value()) {
    return std::unexpected(language.error());
  }
  auto policy = resolve_policy_in_tx(*tx, task_id, submission->classroom_id,
                                     submission->assignment_id);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  const auto source_ref = cms::judge::wire::ObjectRef{
      .bucket = submission->source_bucket,
      .key = submission->source_key,
      .sha256_hex = submission->source_sha256,
      .size_bytes = submission->source_size_bytes,
  };
  const auto now_ms = current_epoch_ms(*tx);
  if (!now_ms.has_value()) {
    return std::unexpected(now_ms.error());
  }
  const auto job = build_judge_job(
      *run_id, input.submission_id, *run_id,
      cms::judge::wire::TaskVersionRef{.task_id = task_id, .task_version = task_version},
      submission->grading, *language, source_ref, *policy, input.request_id, input.traceparent,
      *now_ms);
  auto outbox_id = enqueue_judge_job(*tx, job, input.request_id, input.traceparent);
  if (!outbox_id.has_value()) {
    return std::unexpected(outbox_id.error());
  }
  auto recorded = record_idempotency(*tx, "TriggerRejudge", input.idempotency_key, fingerprint,
                                     *run_id);
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return TriggerRejudgeResult{
      .run_id = *run_id,
      .run_number = *run_number,
      .job_id = *run_id,
      .outbox_event_id = *outbox_id,
  };
}

auto SubmissionStore::set_scoring_policy(const cms::authz::ActorContext& actor,
                                         const SetScoringPolicyInput& input) -> Result<std::string> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_grade,
                                          "submission:grade is required to set a scoring policy");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (!is_privileged_kind(actor.kind)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only admin or service may set scoring policies"));
  }
  if (auto valid = validate_idempotency_key(input.idempotency_key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (input.scope_kind != "task" && input.scope_kind != "classroom" &&
      input.scope_kind != "assignment") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "scope_kind must be task, classroom, or assignment"));
  }
  if (input.scope_id.empty() || input.scope_id.size() > 256 || has_nul(input.scope_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "scope_id is malformed"));
  }
  const auto mode_token = scoring_mode_token(input.mode);
  if (mode_token.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "scoring mode is unspecified"));
  }
  auto weights = parse_subtask_weights_json(input.subtask_weights_json);
  if (!weights.has_value()) {
    return std::unexpected(weights.error());
  }
  if (auto valid = validate_wire_metadata(input.request_id, input.traceparent); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  const auto canonical_weights = format_subtask_weights_json(*weights);
  const std::array<std::string, 6> fields{
      input.scope_kind,
      input.scope_id,
      std::string{mode_token},
      input.fail_fast_subtask ? "1" : "0",
      input.expose_full_test_diagnostics ? "1" : "0",
      canonical_weights,
  };
  const auto fingerprint = fingerprint_strings(fields);
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto lock = tx->acquire_advisory_xact_lock(
      fnv1a("submission:SetScoringPolicy:" + input.idempotency_key));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }
  auto replay = check_idempotency(*tx, "SetScoringPolicy", input.idempotency_key, fingerprint);
  if (!replay.has_value()) {
    return std::unexpected(replay.error());
  }
  if (replay->has_value()) {
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return **replay;
  }
  auto policy_id = new_uuid();
  if (!policy_id.has_value()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "UUID generation failed"));
  }
  const std::array<db::PgParam, 7> params{
      db::PgParam::text(*policy_id),
      db::PgParam::text(input.scope_kind),
      db::PgParam::text(input.scope_id),
      db::PgParam::text(mode_token),
      db::PgParam::text(input.fail_fast_subtask ? "true" : "false"),
      db::PgParam::text(input.expose_full_test_diagnostics ? "true" : "false"),
      db::PgParam::text(canonical_weights),
  };
  auto upserted = tx->exec_params(
      "INSERT INTO task_scoring_policies ("
      "  id, scope_kind, scope_id, scoring_mode, fail_fast_subtask,"
      "  expose_full_test_diagnostics, subtask_weights_json, updated_at"
      ") VALUES ($1::uuid, $2, $3, $4, $5::boolean, $6::boolean, $7::jsonb, now())"
      " ON CONFLICT (scope_kind, scope_id) DO UPDATE SET"
      "  scoring_mode = EXCLUDED.scoring_mode,"
      "  fail_fast_subtask = EXCLUDED.fail_fast_subtask,"
      "  expose_full_test_diagnostics = EXCLUDED.expose_full_test_diagnostics,"
      "  subtask_weights_json = EXCLUDED.subtask_weights_json,"
      "  updated_at = now()"
      " RETURNING id::text",
      params);
  if (!upserted.has_value()) {
    return std::unexpected(upserted.error());
  }
  auto stored_id = std::string{upserted->text(0, 0)};
  auto recorded = record_idempotency(*tx, "SetScoringPolicy", input.idempotency_key, fingerprint,
                                     stored_id);
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return stored_id;
}

auto SubmissionStore::resolve_scoring_policy(const cms::authz::ActorContext& actor,
                                             const std::string& task_id,
                                             const std::string& classroom_id,
                                             const std::string& assignment_id)
    -> Result<ScoringPolicy> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_read,
                                          "submission:read is required to read a scoring policy");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true, "actor kind may not read a scoring policy");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto policy = resolve_policy_in_tx(*tx, task_id, classroom_id, assignment_id);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return policy;
}

auto SubmissionStore::apply_judge_event(const cms::authz::ActorContext& actor,
                                        const cms::judge::wire::JudgeEvent& event,
                                        std::string_view request_id,
                                        std::string_view traceparent) -> Result<bool> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_grade,
                                          "submission:grade is required to apply judge events");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (!is_privileged_kind(actor.kind)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only service or admin may apply judge events"));
  }
  if (!is_uuid_text(event.run_id) || event.submission_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge event identifiers are malformed"));
  }
  if (event.event_kind == cms::judge::wire::JudgeEventKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge event kind is unspecified"));
  }
  const auto effective_request = request_id.empty() ? std::string_view{event.request_id} : request_id;
  const auto effective_trace = traceparent.empty() ? std::string_view{event.traceparent} : traceparent;
  if (auto valid = validate_wire_metadata(effective_request, effective_trace); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto run_lock = tx->acquire_advisory_xact_lock(fnv1a("submission:apply_judge_event:" + event.run_id));
  if (!run_lock.has_value()) {
    return std::unexpected(run_lock.error());
  }
  auto context = load_run_context(*tx, event.run_id);
  if (!context.has_value()) {
    return std::unexpected(context.error());
  }
  if (context->submission_id != event.submission_id) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "judge event submission_id does not match run"));
  }
  if (is_terminal_status(context->status)) {
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return false;
  }
  auto policy = resolve_policy_in_tx(*tx, context->task_id, context->classroom_id,
                                     context->assignment_id);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto changed = true;
  switch (event.event_kind) {
    case cms::judge::wire::JudgeEventKind::compiling: {
      const std::array<db::PgParam, 1> params{db::PgParam::text(event.run_id)};
      auto updated = tx->exec_params(
          "UPDATE submission_runs SET status = 'compiling'"
          " WHERE id = $1::uuid AND status = 'queued'",
          params);
      if (!updated.has_value()) {
        return std::unexpected(updated.error());
      }
      break;
    }
    case cms::judge::wire::JudgeEventKind::compiled: {
      const auto output = cms::judge::wire::truncate_utf8(
          event.compiler_output, cms::judge::wire::MAX_COMPILER_OUTPUT_BYTES);
      const std::array<db::PgParam, 3> params{db::PgParam::text(event.run_id),
                                              db::PgParam::text(output),
                                              db::PgParam::text(event.sandbox_profile_version)};
      auto updated = tx->exec_params(
          "UPDATE submission_runs SET"
          "  compiler_output = CASE WHEN $2 <> '' THEN $2 ELSE compiler_output END,"
          "  sandbox_profile_version = CASE WHEN $3 <> '' THEN $3 ELSE sandbox_profile_version END"
          " WHERE id = $1::uuid",
          params);
      if (!updated.has_value()) {
        return std::unexpected(updated.error());
      }
      break;
    }
    case cms::judge::wire::JudgeEventKind::test_finished: {
      auto result = apply_test_event(*tx, event, event.run_id, *policy);
      if (!result.has_value()) {
        return std::unexpected(result.error());
      }
      changed = *result;
      break;
    }
    case cms::judge::wire::JudgeEventKind::subtask_finished: {
      auto result = apply_subtask_event(*tx, event, event.run_id);
      if (!result.has_value()) {
        return std::unexpected(result.error());
      }
      changed = *result;
      break;
    }
    case cms::judge::wire::JudgeEventKind::run_finished: {
      const auto verdict = cms::judge::wire::verdict_token(event.verdict);
      if (verdict.empty() || event.total_score < 0.0 || event.max_score < 0.0 ||
          !std::isfinite(event.total_score) || !std::isfinite(event.max_score)) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "malformed run_finished event"));
      }
      auto scored = compute_run_score(*tx, *context, event.run_id, *policy, event);
      if (!scored.has_value()) {
        return std::unexpected(scored.error());
      }
      const auto effective_verdict = cms::judge::wire::verdict_token(scored->verdict);
      if (effective_verdict.empty()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "run score produced an unspecified verdict"));
      }
      const auto output = cms::judge::wire::truncate_utf8(
          event.compiler_output, cms::judge::wire::MAX_COMPILER_OUTPUT_BYTES);
      const std::array<db::PgParam, 8> params{
          db::PgParam::text(event.run_id),
          db::PgParam::text(effective_verdict),
          db::PgParam::text(std::to_string(scored->total_score)),
          db::PgParam::text(std::to_string(scored->max_score)),
          db::PgParam::int32(event.time_ms),
          db::PgParam::int32(event.memory_kb),
          db::PgParam::text(output),
          db::PgParam::text(event.sandbox_profile_version),
      };
      auto updated = tx->exec_params(
          "UPDATE submission_runs SET"
          "  status = 'finished', verdict = $2,"
          "  total_score = $3::double precision, max_score = $4::double precision,"
          "  max_time_ms = GREATEST(max_time_ms, $5::int),"
          "  max_memory_kb = GREATEST(max_memory_kb, $6::int),"
          "  compiler_output = CASE WHEN $7 <> '' THEN $7 ELSE compiler_output END,"
          "  sandbox_profile_version = CASE WHEN $8 <> '' THEN $8 ELSE sandbox_profile_version END,"
          "  finished_at = COALESCE(finished_at, now())"
          " WHERE id = $1::uuid"
          "   AND status NOT IN ('finished', 'system_failed')"
          " RETURNING (EXTRACT(EPOCH FROM finished_at) * 1000)::bigint::text",
          params);
      if (!updated.has_value()) {
        return std::unexpected(updated.error());
      }
      if (updated->row_count() == 1 && context->active_run_id.has_value() &&
          *context->active_run_id == event.run_id) {
        auto finished_ms = parse_int64_text(updated->text(0, 0));
        if (!finished_ms.has_value()) {
          return std::unexpected(finished_ms.error());
        }
        auto enqueued = enqueue_graded_event(*tx, *context, event, scored->verdict,
                                             scored->total_score, scored->max_score, *finished_ms,
                                             effective_request, effective_trace);
        if (!enqueued.has_value()) {
          return std::unexpected(enqueued.error());
        }
      }
      break;
    }
    case cms::judge::wire::JudgeEventKind::system_failed: {
      const std::array<db::PgParam, 2> params{db::PgParam::text(event.run_id),
                                              db::PgParam::text("system_failed")};
      auto updated = tx->exec_params(
          "UPDATE submission_runs SET"
          "  status = 'system_failed', verdict = $2, finished_at = COALESCE(finished_at, now())"
          " WHERE id = $1::uuid"
          "   AND status NOT IN ('finished', 'system_failed')"
          " RETURNING (EXTRACT(EPOCH FROM finished_at) * 1000)::bigint::text",
          params);
      if (!updated.has_value()) {
        return std::unexpected(updated.error());
      }
      if (updated->row_count() == 1 && context->active_run_id.has_value() &&
          *context->active_run_id == event.run_id) {
        auto finished_ms = parse_int64_text(updated->text(0, 0));
        if (!finished_ms.has_value()) {
          return std::unexpected(finished_ms.error());
        }
        auto enqueued = enqueue_graded_event(*tx, *context, event,
                                             cms::judge::wire::Verdict::system_failed, 0.0,
                                             event.max_score, *finished_ms, effective_request,
                                             effective_trace);
        if (!enqueued.has_value()) {
          return std::unexpected(enqueued.error());
        }
      }
      break;
    }
    case cms::judge::wire::JudgeEventKind::unspecified:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "judge event kind is unspecified"));
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return changed;
}

auto SubmissionStore::erase_principal(const cms::authz::ActorContext& actor,
                                      std::string_view principal_id, std::string_view request_id,
                                      std::string_view traceparent) -> Result<std::int64_t> {
  if (!is_privileged_kind(actor.kind)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only service or admin may erase a principal"));
  }
  if (auto permitted = require_capability(actor, cms::authz::Capability::user_write,
                                          "user:write is required to erase a principal");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (!is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "principal_id must be a UUID"));
  }
  auto effective_request = request_id.empty() ? std::string{"account-closed"} : std::string{request_id};
  auto effective_trace = traceparent.empty() ? random_traceparent() : std::string{traceparent};
  if (auto valid = validate_wire_metadata(effective_request, effective_trace); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  auto sources = tx->exec_params(
      "SELECT id::text, source_bucket, source_key, source_sha256, source_size_bytes::text"
      " FROM submissions WHERE principal_id = $1::uuid ORDER BY id ASC FOR UPDATE",
      params);
  if (!sources.has_value()) {
    return std::unexpected(sources.error());
  }
  auto refs = std::vector<std::pair<std::string, cms::judge::wire::ObjectRef>>{};
  for (int row = 0; row < sources->row_count(); ++row) {
    auto size = parse_int64_text(sources->text(row, 4));
    if (!size.has_value()) {
      return std::unexpected(size.error());
    }
    refs.emplace_back(
        std::string{sources->text(row, 0)},
        cms::judge::wire::ObjectRef{
            .bucket = std::string{sources->text(row, 1)},
            .key = std::string{sources->text(row, 2)},
            .sha256_hex = std::string{sources->text(row, 3)},
            .size_bytes = *size,
        });
  }
  auto detached = tx->exec_params(
      "UPDATE submissions SET active_run_id = NULL WHERE principal_id = $1::uuid", params);
  if (!detached.has_value()) {
    return std::unexpected(detached.error());
  }
  for (const auto& [submission_id, ref] : refs) {
    auto enqueued = enqueue_source_delete(*tx, submission_id, principal_id, ref, effective_request,
                                          effective_trace);
    if (!enqueued.has_value()) {
      return std::unexpected(enqueued.error());
    }
  }
  auto deleted = tx->exec_params(
      "DELETE FROM submissions WHERE principal_id = $1::uuid", params);
  if (!deleted.has_value()) {
    return std::unexpected(deleted.error());
  }
  const auto removed = deleted->affected_rows();
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return removed;
}

auto SubmissionStore::load_run_diagnostics(const cms::authz::ActorContext& actor,
                                           std::string_view run_id)
    -> Result<std::vector<SubtaskScore>> {
  if (auto permitted = require_capability(actor, cms::authz::Capability::submission_read,
                                          "submission:read is required to read run diagnostics");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (auto permitted = require_kind(actor, true, "actor kind may not read run diagnostics");
      !permitted.has_value()) {
    return std::unexpected(permitted.error());
  }
  if (!is_uuid_text(run_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "run_id must be a UUID"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
  auto run_submission = tx->exec_params(
      "SELECT s.principal_id::text, r.target_task_id, COALESCE(s.classroom_id::text, ''),"
      " COALESCE(s.assignment_id::text, '')"
      " FROM submission_runs r JOIN submissions s ON s.id = r.submission_id"
      " WHERE r.id = $1::uuid",
      params);
  if (!run_submission.has_value()) {
    return std::unexpected(run_submission.error());
  }
  if (run_submission->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission run not found"));
  }
  if (is_own_scoped_kind(actor.kind) &&
      run_submission->text(0, 0) != actor.principal_id) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "actor may read only their own run diagnostics"));
  }
  auto policy = resolve_policy_in_tx(*tx, run_submission->text(0, 1), run_submission->text(0, 2),
                                     run_submission->text(0, 3));
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto subtasks = tx->exec_params(
      "SELECT subtask_position::text, earned_points::text, max_points::text, aggregate_verdict,"
      " short_circuited::text"
      " FROM subtask_results WHERE run_id = $1::uuid ORDER BY subtask_position ASC",
      params);
  if (!subtasks.has_value()) {
    return std::unexpected(subtasks.error());
  }
  auto tests = tx->exec_params(
      "SELECT subtask_position::text, test_ordinal::text, verdict, time_ms::text,"
      " memory_kb::text, score_fraction::text, checker_message"
      " FROM testcase_results WHERE run_id = $1::uuid"
      " ORDER BY subtask_position ASC, test_ordinal ASC",
      params);
  if (!tests.has_value()) {
    return std::unexpected(tests.error());
  }
  auto grouped = std::map<std::int32_t, std::vector<TestCaseResult>>{};
  for (int row = 0; row < tests->row_count(); ++row) {
    auto position = parse_int32_text(tests->text(row, 0));
    auto ordinal = parse_int32_text(tests->text(row, 1));
    auto verdict = cms::judge::wire::parse_verdict_token(tests->text(row, 2));
    auto time_ms = parse_int32_text(tests->text(row, 3));
    auto memory_kb = parse_int32_text(tests->text(row, 4));
    auto fraction = parse_double_text(tests->text(row, 5));
    if (!position.has_value() || !ordinal.has_value() || !verdict.has_value() ||
        !time_ms.has_value() || !memory_kb.has_value() || !fraction.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed testcase_results row"));
    }
    grouped[*position].push_back(TestCaseResult{
        .subtask_position = *position,
        .test_ordinal = *ordinal,
        .verdict = *verdict,
        .time_ms = *time_ms,
        .memory_kb = *memory_kb,
        .score_fraction = *fraction,
        .checker_message = std::string{tests->text(row, 6)},
    });
  }
  auto result = std::vector<SubtaskScore>{};
  for (int row = 0; row < subtasks->row_count(); ++row) {
    auto position = parse_int32_text(subtasks->text(row, 0));
    auto earned = parse_double_text(subtasks->text(row, 1));
    auto max = parse_double_text(subtasks->text(row, 2));
    auto verdict = cms::judge::wire::parse_verdict_token(subtasks->text(row, 3));
    if (!position.has_value() || !earned.has_value() || !max.has_value() || !verdict.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask_results row"));
    }
    auto subtask_score = SubtaskScore{
        .subtask_position = *position,
        .earned_points = *earned,
        .max_points = *max,
        .aggregate_verdict = *verdict,
        .short_circuited = is_true_text(subtasks->text(row, 4)),
        .testcases = {},
    };
    auto found = grouped.find(*position);
    if (found != grouped.end()) {
      subtask_score.testcases = std::move(found->second);
    }
    if (!policy->expose_full_test_diagnostics) {
      auto first_failure = subtask_score.testcases.end();
      for (auto it = subtask_score.testcases.begin(); it != subtask_score.testcases.end(); ++it) {
        if (it->verdict != cms::judge::wire::Verdict::ok &&
            it->verdict != cms::judge::wire::Verdict::partially_correct) {
          first_failure = it;
          break;
        }
      }
      for (auto it = subtask_score.testcases.begin(); it != subtask_score.testcases.end(); ++it) {
        if (it != first_failure) {
          it->checker_message.clear();
        }
      }
    }
    result.push_back(std::move(subtask_score));
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return result;
}

auto SubmissionStore::submission_owner(std::string_view submission_id) -> Result<std::string> {
  if (!is_uuid_text(submission_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "submission_id must be a UUID"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(submission_id)};
  auto result = conn->exec_params(
      "SELECT principal_id::text FROM submissions WHERE id = $1::uuid", params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission not found"));
  }
  return std::string{result->text(0, 0)};
}

auto SubmissionStore::diagnostics_exposed(std::string_view submission_id) -> Result<bool> {
  if (!is_uuid_text(submission_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "submission_id must be a UUID"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(submission_id)};
  auto result = tx->exec_params(
      "SELECT task_id, COALESCE(classroom_id::text, ''), COALESCE(assignment_id::text, '')"
      " FROM submissions WHERE id = $1::uuid",
      params);
  if (!result.has_value()) {
    return std::unexpected(result.error());
  }
  if (result->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "submission not found"));
  }
  auto policy = resolve_policy_in_tx(*tx, result->text(0, 0), result->text(0, 1),
                                     result->text(0, 2));
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return policy->expose_full_test_diagnostics;
}

}  // namespace cms::submission
