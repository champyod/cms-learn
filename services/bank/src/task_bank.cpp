#include <cms/bank/task_bank.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/bank/mathml_sanitizer.hpp>
#include <cms/bank/task_manifest.hpp>
#include <cms/db/outbox_store.hpp>
#include <cms/db/pg_pool.hpp>

#include "task_idempotency.hpp"

namespace cms::bank {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

[[nodiscard]] auto is_blank(std::string_view text) noexcept -> bool {
  return std::ranges::all_of(text, [](char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
  });
}

[[nodiscard]] auto is_slug(std::string_view text) noexcept -> bool {
  if (text.size() < 2U || text.size() > 64U) {
    return false;
  }
  const auto is_alnum_lower = [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
  };
  if (!is_alnum_lower(text.front())) {
    return false;
  }
  return std::ranges::all_of(text, [&](char ch) { return is_alnum_lower(ch) || ch == '-'; });
}

[[nodiscard]] auto is_hex64(std::string_view text) noexcept -> bool {
  if (text.size() != 64U) {
    return false;
  }
  return std::ranges::all_of(
      text, [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); });
}

[[nodiscard]] auto is_uuid(std::string_view text) noexcept -> bool {
  if (text.size() != 36U) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8U || i == 13U || i == 18U || i == 23U) {
      if (ch != '-') {
        return false;
      }
      continue;
    }
    const bool is_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                        (ch >= 'A' && ch <= 'F');
    if (!is_hex) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] auto generate_uuid_v7() -> Result<std::string> {
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  struct timespec ts{};
  std::int64_t ms = 0;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    ms = static_cast<std::int64_t>(ts.tv_sec) * 1000LL +
         static_cast<std::int64_t>(ts.tv_nsec / 1000000L);
  }
  const auto u_ms = static_cast<std::uint64_t>(ms);
  raw[0] = static_cast<std::uint8_t>((u_ms >> 40U) & 0xFFU);
  raw[1] = static_cast<std::uint8_t>((u_ms >> 32U) & 0xFFU);
  raw[2] = static_cast<std::uint8_t>((u_ms >> 24U) & 0xFFU);
  raw[3] = static_cast<std::uint8_t>((u_ms >> 16U) & 0xFFU);
  raw[4] = static_cast<std::uint8_t>((u_ms >> 8U) & 0xFFU);
  raw[5] = static_cast<std::uint8_t>(u_ms & 0xFFU);
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x70U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);

  std::string out;
  out.reserve(36);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (i == 4U || i == 6U || i == 8U || i == 10U) {
      out.push_back('-');
    }
    out.push_back(HEX_DIGITS[(static_cast<unsigned>(raw[i]) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[raw[i] & 0x0FU]);
  }
  return out;
}

[[nodiscard]] auto lock_key(std::string_view domain, std::string_view value) -> Result<std::int64_t> {
  std::array<unsigned char, crypto_generichash_BYTES> digest{};
  std::string material{domain};
  material.push_back(':');
  material.append(value);
  const auto hash = crypto_generichash(digest.data(), digest.size(),
                                             reinterpret_cast<const unsigned char*>(
                                                 material.data()),
                                             material.size(), nullptr, 0);
  if (hash != 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "libsodium hash failed"));
  }
  std::uint64_t key = 0;
  for (std::size_t i = 0; i < 8U; ++i) {
    key = (key << 8U) | digest[i];
  }
  return static_cast<std::int64_t>(key);
}

[[nodiscard]] auto acquire_lock(cms::db::PgTransaction& tx, std::string_view domain,
                                std::string_view value) -> Result<void> {
  auto key = lock_key(domain, value);
  if (!key.has_value()) {
    return std::unexpected(key.error());
  }
  return tx.acquire_advisory_xact_lock(*key);
}

[[nodiscard]] auto replay_published_tx(cms::db::PgTransaction& tx, std::string_view task_id,
                                       std::int32_t task_version) -> Result<PublishTaskResult> {
  const std::array<cms::db::PgParam, 2> params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  auto rev = tx.exec_params(
      "SELECT status, published_at::text FROM task_revisions"
      " WHERE task_id = $1 AND task_version = $2",
      params);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  if (rev->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "task revision not found"));
  }
  if (rev->text(0, 0) != "published") {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "task revision is not certified for publishing"));
  }
  auto event = tx.exec_params(
      "SELECT id::text FROM outbox_events WHERE aggregate_type = 'task_revision'"
      " AND aggregate_id = $1 AND subject = $2 LIMIT 1",
      std::array<cms::db::PgParam, 2>{
          cms::db::PgParam::text(std::string{task_id} + "@" + std::to_string(task_version)),
          cms::db::PgParam::text(TASK_PUBLISHED_SUBJECT),
      });
  if (!event.has_value()) {
    return std::unexpected(event.error());
  }
  if (auto committed = tx.commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return PublishTaskResult{
      .status = "published",
      .published_at = std::string{rev->text(0, 1)},
      .outbox_event_id = event->row_count() > 0 ? std::string{event->text(0, 0)} : std::string{},
  };
}

[[nodiscard]] auto parse_int32(std::string_view text) -> Result<std::int32_t> {
  std::int32_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "malformed integer read from database"));
  }
  return value;
}

[[nodiscard]] auto parse_int64(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed int64 read from database"));
  }
  return value;
}

[[nodiscard]] auto encode_text_array(std::span<const std::string> values) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0U) {
      out.push_back(',');
    }
    out.push_back('"');
    for (const char ch : values[i]) {
      if (ch == '\\' || ch == '"') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    out.push_back('"');
  }
  out.push_back('}');
  return out;
}

[[nodiscard]] auto decode_text_array(std::string_view literal) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (literal.size() < 2U || literal.front() != '{' || literal.back() != '}') {
    return out;
  }
  const std::string_view body = literal.substr(1U, literal.size() - 2U);
  if (body.empty()) {
    return out;
  }
  std::size_t i = 0;
  while (i < body.size()) {
    std::string item;
    if (body[i] == '"') {
      ++i;
      while (i < body.size() && body[i] != '"') {
        if (body[i] == '\\' && i + 1U < body.size()) {
          ++i;
        }
        item.push_back(body[i]);
        ++i;
      }
      if (i < body.size()) {
        ++i;
      }
    } else {
      const std::size_t start = i;
      while (i < body.size() && body[i] != ',') {
        ++i;
      }
      item.assign(body.substr(start, i - start));
    }
    out.push_back(std::move(item));
    if (i < body.size() && body[i] == ',') {
      ++i;
    }
  }
  return out;
}

[[nodiscard]] auto is_json_array_shape(std::string_view json) -> bool {
  std::size_t start = 0;
  while (start < json.size() && (json[start] == ' ' || json[start] == '\t' ||
                                 json[start] == '\n' || json[start] == '\r')) {
    ++start;
  }
  std::size_t end = json.size();
  while (end > start && (json[end - 1U] == ' ' || json[end - 1U] == '\t' ||
                         json[end - 1U] == '\n' || json[end - 1U] == '\r')) {
    --end;
  }
  return end >= start + 2U && json[start] == '[' && json[end - 1U] == ']';
}

[[nodiscard]] auto encode_int32_array(std::span<const std::int32_t> values) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0U) {
      out.push_back(',');
    }
    out.append(std::to_string(values[i]));
  }
  out.push_back('}');
  return out;
}

[[nodiscard]] auto insert_revision_translations(cms::db::PgTransaction& tx,
                                                std::string_view task_id,
                                                std::int32_t task_version,
                                                std::span<const TaskTranslationRecord> rows)
    -> Result<void> {
  for (const auto& row : rows) {
    if (is_blank(row.title)) {
      continue;
    }
    const std::array<cms::db::PgParam, 5> params{
        cms::db::PgParam::text(task_id),
        cms::db::PgParam::int32(task_version),
        cms::db::PgParam::text(row.locale_tag),
        cms::db::PgParam::text(row.title),
        cms::db::PgParam::text(row.statement_html),
    };
    auto res = tx.exec_params(
        "INSERT INTO task_revision_translations ("
        "  task_id, task_version, locale_tag, title, statement_html"
        ") VALUES ($1, $2, $3, $4, $5)"
        " ON CONFLICT (task_id, task_version, locale_tag) DO UPDATE SET"
        "   title = EXCLUDED.title, statement_html = EXCLUDED.statement_html",
        params);
    if (!res.has_value()) {
      return std::unexpected(res.error());
    }
  }
  return {};
}

[[nodiscard]] auto load_revision_translations(cms::db::PgConnection& conn,
                                              std::string_view task_id,
                                              std::int32_t task_version)
    -> Result<std::vector<TaskTranslationRecord>> {
  const std::array<cms::db::PgParam, 2> params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  auto res = conn.exec_params(
      "SELECT locale_tag, title, statement_html FROM task_revision_translations"
      " WHERE task_id = $1 AND task_version = $2 ORDER BY locale_tag ASC",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  std::vector<TaskTranslationRecord> out;
  out.reserve(static_cast<std::size_t>(res->row_count()));
  for (int row = 0; row < res->row_count(); ++row) {
    out.push_back(TaskTranslationRecord{
        .locale_tag = std::string{res->text(row, 0)},
        .title = std::string{res->text(row, 1)},
        .statement_html = std::string{res->text(row, 2)},
    });
  }
  return out;
}

[[nodiscard]] auto load_revision_translations_tx(cms::db::PgTransaction& tx,
                                                 std::string_view task_id,
                                                 std::int32_t task_version)
    -> Result<std::vector<TaskTranslationRecord>> {
  const std::array<cms::db::PgParam, 2> params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  auto res = tx.exec_params(
      "SELECT locale_tag, title, statement_html FROM task_revision_translations"
      " WHERE task_id = $1 AND task_version = $2 ORDER BY locale_tag ASC",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  std::vector<TaskTranslationRecord> out;
  out.reserve(static_cast<std::size_t>(res->row_count()));
  for (int row = 0; row < res->row_count(); ++row) {
    out.push_back(TaskTranslationRecord{
        .locale_tag = std::string{res->text(row, 0)},
        .title = std::string{res->text(row, 1)},
        .statement_html = std::string{res->text(row, 2)},
    });
  }
  return out;
}

[[nodiscard]] auto load_summary_titles(cms::db::PgConnection& conn,
                                       std::span<TaskSummary> summaries) -> Result<void> {
  if (summaries.empty()) {
    return {};
  }
  std::vector<std::string> task_ids;
  std::vector<std::int32_t> versions;
  std::map<std::pair<std::string_view, std::int32_t>, std::size_t> index;
  task_ids.reserve(summaries.size());
  versions.reserve(summaries.size());
  for (std::size_t i = 0; i < summaries.size(); ++i) {
    task_ids.push_back(summaries[i].task_id);
    versions.push_back(summaries[i].task_version);
    index.emplace(std::pair<std::string_view, std::int32_t>{summaries[i].task_id,
                                                            summaries[i].task_version},
                  i);
  }
  const std::array<cms::db::PgParam, 2> params{
      cms::db::PgParam::text(encode_text_array(task_ids)),
      cms::db::PgParam::text(encode_int32_array(versions)),
  };
  auto res = conn.exec_params(
      "SELECT t.task_id, t.task_version, t.locale_tag, t.title"
      " FROM task_revision_translations t"
      " JOIN unnest($1::text[], $2::int[]) AS k(task_id, task_version)"
      "   ON t.task_id = k.task_id AND t.task_version = k.task_version"
      " ORDER BY t.locale_tag ASC",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  for (int row = 0; row < res->row_count(); ++row) {
    auto ver = parse_int32(res->text(row, 1));
    if (!ver.has_value()) {
      return std::unexpected(ver.error());
    }
    const auto it = index.find({res->text(row, 0), *ver});
    if (it != index.end()) {
      summaries[it->second].titles.emplace(std::string{res->text(row, 2)},
                                           std::string{res->text(row, 3)});
    }
  }
  return {};
}

struct CommonTaskFields {
  std::string_view task_id;
  std::string_view origin;
  std::string_view task_kind;
  std::string_view checker_kind;
  std::string_view title_en;
  std::string_view title_th;
  std::int32_t difficulty{0};
  std::span<const std::string> topic_ids;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t points{0};
  std::span<const std::string> allowed_languages;
  std::string_view subtasks_json;
  std::string_view archive_bucket;
  std::string_view archive_key;
  std::string_view archive_sha256;
  std::int64_t archive_size_bytes{0};
  std::string_view content_hash_sha256;
  bool allow_empty_legacy_titles{false};
};

[[nodiscard]] auto validate_common_fields(const CommonTaskFields& fields) -> Result<void> {
  if (is_blank(fields.task_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_id must be non-empty"));
  }
  if (fields.origin != "original" && fields.origin != "imported" && fields.origin != "ai") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid task origin"));
  }
  if (fields.task_kind != "batch" && fields.task_kind != "interactive" &&
      fields.task_kind != "grader_linked" && fields.task_kind != "output_only") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid task_kind"));
  }
  if (fields.checker_kind != "standard" && fields.checker_kind != "token" &&
      fields.checker_kind != "testlib" && fields.checker_kind != "interactive") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid checker_kind"));
  }
  if (!fields.allow_empty_legacy_titles &&
      (is_blank(fields.title_en) || is_blank(fields.title_th))) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "title_en and title_th must be non-empty"));
  }
  if (fields.difficulty < 800 || fields.difficulty > 3500 || fields.difficulty % 100 != 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "difficulty must be in 800..3500 in steps of 100"));
  }
  if (fields.time_limit_ms < 100 || fields.time_limit_ms > 20000) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "time_limit_ms must be in 100..20000"));
  }
  if (fields.memory_used_limit_mb < 16 || fields.memory_used_limit_mb > 1024 ||
      fields.memory_reserved_limit_mb < 16 || fields.memory_reserved_limit_mb > 1024 ||
      fields.memory_used_limit_mb > fields.memory_reserved_limit_mb) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "memory limits must be in 16..1024 with used <= reserved"));
  }
  if (fields.points < 1 || fields.points > 1000) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "points must be in 1..1000"));
  }
  if (fields.topic_ids.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "topic_ids must be non-empty"));
  }
  if (fields.allowed_languages.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "allowed_languages must be non-empty"));
  }
  for (const auto& language : fields.allowed_languages) {
    if (canonical_language_token(language).empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "unknown allowed_languages entry: " + language));
    }
  }
  if (!is_json_array_shape(fields.subtasks_json)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "subtasks_json must be a JSON array"));
  }
  if (is_blank(fields.archive_bucket) || is_blank(fields.archive_key)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "archive_bucket and archive_key are required"));
  }
  if (!is_hex64(fields.archive_sha256) || !is_hex64(fields.content_hash_sha256)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "archive_sha256 and content_hash_sha256 must be 64 lower hex"));
  }
  if (fields.archive_size_bytes <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "archive_ref.size_bytes must be positive"));
  }
  return {};
}

[[nodiscard]] auto check_cap(const cms::authz::ActorContext& actor, cms::authz::Capability cap,
                             std::string_view message) -> Result<void> {
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty() ||
      !actor.effective_caps.has(cap)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, message));
  }
  return {};
}

[[nodiscard]] auto read_task_revision(const cms::db::PgResult& res, int row)
    -> Result<TaskRevision> {
  auto ver = parse_int32(res.text(row, 1));
  auto diff = parse_int32(res.text(row, 11));
  auto tl = parse_int32(res.text(row, 13));
  auto mu = parse_int32(res.text(row, 14));
  auto mr = parse_int32(res.text(row, 15));
  auto pts = parse_int32(res.text(row, 16));
  if (!ver.has_value()) {
    return std::unexpected(ver.error());
  }
  if (!diff.has_value()) {
    return std::unexpected(diff.error());
  }
  if (!tl.has_value()) {
    return std::unexpected(tl.error());
  }
  if (!mu.has_value()) {
    return std::unexpected(mu.error());
  }
  if (!mr.has_value()) {
    return std::unexpected(mr.error());
  }
  if (!pts.has_value()) {
    return std::unexpected(pts.error());
  }

  TaskRevision rev;
  rev.task_id = std::string{res.text(row, 0)};
  rev.task_version = *ver;
  rev.ownership_mode = std::string{res.text(row, 2)};
  if (!res.is_null(row, 3)) {
    rev.git_commit_sha = std::string{res.text(row, 3)};
  }
  rev.origin = std::string{res.text(row, 4)};
  rev.task_kind = std::string{res.text(row, 5)};
  rev.checker_kind = std::string{res.text(row, 6)};
  rev.status = std::string{res.text(row, 7)};
  rev.certification_outcome = std::string{res.text(row, 8)};
  rev.title_en = std::string{res.text(row, 9)};
  rev.title_th = std::string{res.text(row, 10)};
  rev.difficulty = *diff;
  rev.topic_ids = decode_text_array(res.text(row, 12));
  rev.time_limit_ms = *tl;
  rev.memory_used_limit_mb = *mu;
  rev.memory_reserved_limit_mb = *mr;
  rev.points = *pts;
  rev.allowed_languages = decode_text_array(res.text(row, 17));
  rev.subtasks_json = std::string{res.text(row, 18)};
  rev.statement_en_html = std::string{res.text(row, 19)};
  rev.statement_th_html = std::string{res.text(row, 20)};
  rev.examples_json = std::string{res.text(row, 21)};
  rev.starter_source = std::string{res.text(row, 22)};
  rev.archive_bucket = std::string{res.text(row, 23)};
  rev.archive_key = std::string{res.text(row, 24)};
  rev.archive_sha256 = std::string{res.text(row, 25)};
  auto archive_size = parse_int64(res.text(row, 26));
  if (!archive_size.has_value()) {
    return std::unexpected(archive_size.error());
  }
  rev.archive_size_bytes = *archive_size;
  rev.content_hash_sha256 = std::string{res.text(row, 27)};
  if (!res.is_null(row, 28)) {
    rev.approved_by_principal_id = std::string{res.text(row, 28)};
  }
  if (!res.is_null(row, 29)) {
    rev.approved_at = std::string{res.text(row, 29)};
  }
  if (!res.is_null(row, 30)) {
    rev.published_at = std::string{res.text(row, 30)};
  }
  rev.created_at = std::string{res.text(row, 31)};
  return rev;
}

constexpr std::string_view TASK_REVISION_COLUMNS =
    "task_id, task_version, ownership_mode, git_commit_sha, origin, task_kind, checker_kind,"
    " status, certification_outcome, title_en, title_th, difficulty, topic_ids::text,"
    " time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb, points,"
    " allowed_languages::text, subtasks_json::text, statement_en_html, statement_th_html,"
    " examples_json::text, starter_source,"
    " archive_bucket, archive_key, archive_sha256, archive_size_bytes::text, content_hash_sha256,"
    " approved_by_principal_id::text, approved_at::text, published_at::text, created_at::text";

[[nodiscard]] auto narrow_classrooms(const cms::authz::ActorContext& actor,
                                     std::span<const std::string> requested)
    -> Result<std::vector<std::string>> {
  if (requested.empty()) {
    return std::vector<std::string>{actor.classroom_memberships};
  }
  std::vector<std::string> narrowed;
  for (const auto& room : requested) {
    if (std::ranges::find(actor.classroom_memberships, room) == actor.classroom_memberships.end()) {
      return std::unexpected(Error::make(ErrorCode::permission_denied,
                                         "classroom is not a membership of the authenticated actor"));
    }
    narrowed.push_back(room);
  }
  return narrowed;
}

[[nodiscard]] auto version_resource(std::string_view task_id, std::int32_t version,
                                    bool flag = false) -> std::string {
  return std::string{task_id} + "@" + std::to_string(version) + "@" + (flag ? "1" : "0");
}

struct ParsedVersionResource {
  std::string task_id;
  std::int32_t version{0};
  bool flag{false};
};

[[nodiscard]] auto parse_version_resource(std::string_view resource)
    -> Result<ParsedVersionResource> {
  const std::size_t first = resource.rfind('@');
  const std::size_t second = first == std::string_view::npos ? std::string_view::npos
                                                             : resource.rfind('@', first - 1U);
  if (first == std::string_view::npos || second == std::string_view::npos || second == 0U ||
      first <= second + 1U) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "malformed idempotency resource reference"));
  }
  auto version = parse_int32(resource.substr(second + 1U, first - second - 1U));
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  return ParsedVersionResource{
      .task_id = std::string{resource.substr(0, second)},
      .version = *version,
      .flag = resource.substr(first + 1U) == "1",
  };
}

[[nodiscard]] auto check_access_conn(cms::db::PgConnection& conn,
                                     const cms::authz::ActorContext& actor,
                                     std::string_view task_id,
                                     std::span<const std::string> classroom_ids)
    -> Result<TaskAccessResult> {
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return TaskAccessResult{.allowed = false, .reason = "unauthenticated actor"};
  }
  auto rooms = narrow_classrooms(actor, classroom_ids);
  if (!rooms.has_value()) {
    return std::unexpected(rooms.error());
  }
  const std::array<cms::db::PgParam, 4> params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(encode_text_array(actor.org_memberships)),
      cms::db::PgParam::text(encode_text_array(*rooms)),
  };
  auto res = conn.exec_params(
      "SELECT"
      "  EXISTS (SELECT 1 FROM task_visibility_grants g WHERE g.task_id = $1 AND g.allow = false"
      "    AND (g.scope_kind = 'public' OR"
      "         (g.scope_kind = 'organization' AND g.scope_id = ANY($3::text[])) OR"
      "         (g.scope_kind = 'classroom' AND g.scope_id = ANY($4::text[])) OR"
      "         (g.scope_kind = 'principal' AND g.scope_id = $2))) AS has_deny,"
      "  EXISTS (SELECT 1 FROM task_visibility_grants g WHERE g.task_id = $1 AND g.allow = true"
      "    AND (g.scope_kind = 'public' OR"
      "         (g.scope_kind = 'organization' AND g.scope_id = ANY($3::text[])) OR"
      "         (g.scope_kind = 'classroom' AND g.scope_id = ANY($4::text[])) OR"
      "         (g.scope_kind = 'principal' AND g.scope_id = $2))) AS has_allow",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const bool has_deny = res->text(0, 0) == "t";
  const bool has_allow = res->text(0, 1) == "t";
  if (has_deny) {
    return TaskAccessResult{.allowed = false, .reason = "explicit deny grant"};
  }
  if (has_allow) {
    return TaskAccessResult{.allowed = true, .reason = "visibility grant"};
  }
  if (actor.kind == cms::authz::ActorKind::service &&
      actor.effective_caps.has(cms::authz::Capability::content_read)) {
    return TaskAccessResult{.allowed = true, .reason = "service principal"};
  }
  return TaskAccessResult{.allowed = false, .reason = "no matching grant"};
}

void append_varint(std::vector<std::byte>& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::byte>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<std::byte>(value));
}

void append_bytes_field(std::vector<std::byte>& out, std::uint32_t field_number,
                        std::span<const std::byte> data) {
  append_varint(out, (static_cast<std::uint64_t>(field_number) << 3U) | 2U);
  append_varint(out, data.size());
  out.insert(out.end(), data.begin(), data.end());
}

void append_string_field(std::vector<std::byte>& out, std::uint32_t field_number,
                         std::string_view text) {
  append_varint(out, (static_cast<std::uint64_t>(field_number) << 3U) | 2U);
  append_varint(out, text.size());
  for (const char ch : text) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
}

void append_varint_field(std::vector<std::byte>& out, std::uint32_t field_number,
                         std::uint64_t value) {
  append_varint(out, (static_cast<std::uint64_t>(field_number) << 3U) | 0U);
  append_varint(out, value);
}

}  // namespace

auto is_valid_locale_tag(std::string_view locale_tag) noexcept -> bool {
  if (locale_tag.size() < 2U || locale_tag.size() > 64U) {
    return false;
  }
  const auto is_lower = [](char ch) noexcept { return ch >= 'a' && ch <= 'z'; };
  const auto is_alnum = [](char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
  };
  std::size_t pos = 0;
  std::size_t primary_len = 0;
  while (pos < locale_tag.size() && locale_tag[pos] != '-') {
    if (!is_lower(locale_tag[pos])) {
      return false;
    }
    ++pos;
    ++primary_len;
  }
  if (primary_len < 2U || primary_len > 3U) {
    return false;
  }
  while (pos < locale_tag.size()) {
    if (locale_tag[pos] != '-') {
      return false;
    }
    ++pos;
    std::size_t sub_len = 0;
    while (pos < locale_tag.size() && locale_tag[pos] != '-') {
      if (!is_alnum(locale_tag[pos])) {
        return false;
      }
      ++pos;
      ++sub_len;
    }
    if (sub_len < 2U || sub_len > 8U) {
      return false;
    }
  }
  return true;
}

auto encode_task_published_event(std::string_view task_id, std::int32_t task_version,
                                 std::string_view ownership_mode,
                                 std::string_view content_hash_sha256,
                                 std::int64_t published_epoch_seconds) -> std::vector<std::byte> {
  std::vector<std::byte> ref_msg;
  append_string_field(ref_msg, 1, task_id);
  append_varint_field(ref_msg, 2, static_cast<std::uint64_t>(static_cast<std::int64_t>(task_version)));

  std::vector<std::byte> ts_msg;
  append_varint_field(ts_msg, 1, static_cast<std::uint64_t>(published_epoch_seconds));

  std::uint64_t mode_enum = 0;
  if (ownership_mode == "git_managed") {
    mode_enum = 1;
  } else if (ownership_mode == "platform_managed") {
    mode_enum = 2;
  }

  std::vector<std::byte> out;
  append_bytes_field(out, 1, ref_msg);
  append_varint_field(out, 2, mode_enum);
  append_string_field(out, 3, content_hash_sha256);
  append_bytes_field(out, 4, ts_msg);
  return out;
}

TaskBankService::TaskBankService(std::shared_ptr<cms::db::PgPool> pool) : pool_(std::move(pool)) {}

auto TaskBankService::upsert_topic(const cms::authz::ActorContext& actor, const TopicRecord& topic)
    -> Result<void> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to modify topic metadata");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (!is_slug(topic.id) || is_blank(topic.label_en) || is_blank(topic.label_th)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "topic requires valid slug id and en/th labels"));
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<cms::db::PgParam, 3> params{
      cms::db::PgParam::text(topic.id),
      cms::db::PgParam::text(topic.label_en),
      cms::db::PgParam::text(topic.label_th),
  };
  auto res = conn->exec_params(
      "INSERT INTO topics (id, label_en, label_th) VALUES ($1, $2, $3)"
      " ON CONFLICT (id) DO UPDATE SET label_en = EXCLUDED.label_en, label_th = EXCLUDED.label_th",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto TaskBankService::upsert_track(const cms::authz::ActorContext& actor, const TrackRecord& track)
    -> Result<void> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to modify track metadata");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (!is_slug(track.id) || is_blank(track.title_en) || is_blank(track.title_th)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "track requires valid slug id and en/th titles"));
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<cms::db::PgParam, 4> params{
      cms::db::PgParam::text(track.id),
      cms::db::PgParam::text(track.title_en),
      cms::db::PgParam::text(track.title_th),
      cms::db::PgParam::int32(track.sort_order),
  };
  auto res = conn->exec_params(
      "INSERT INTO tracks (id, title_en, title_th, sort_order) VALUES ($1, $2, $3, $4)"
      " ON CONFLICT (id) DO UPDATE SET"
      "   title_en = EXCLUDED.title_en, title_th = EXCLUDED.title_th,"
      "   sort_order = EXCLUDED.sort_order",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto TaskBankService::upsert_track_stage(const cms::authz::ActorContext& actor,
                                         const TrackStageRecord& stage) -> Result<void> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to modify track stage metadata");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (is_blank(stage.id) || is_blank(stage.track_id) || stage.topic_ids.empty() ||
      stage.min_difficulty < 800 || stage.max_difficulty > 3500 ||
      stage.min_difficulty > stage.max_difficulty) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid track_stage fields or difficulty band"));
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  const std::array<cms::db::PgParam, 8> params{
      cms::db::PgParam::text(stage.id),
      cms::db::PgParam::text(stage.track_id),
      cms::db::PgParam::text(stage.title_en),
      cms::db::PgParam::text(stage.title_th),
      cms::db::PgParam::text(encode_text_array(stage.topic_ids)),
      cms::db::PgParam::int32(stage.min_difficulty),
      cms::db::PgParam::int32(stage.max_difficulty),
      cms::db::PgParam::int32(stage.sort_order),
  };
  auto res = conn->exec_params(
      "INSERT INTO track_stages (id, track_id, title_en, title_th, topic_ids,"
      " min_difficulty, max_difficulty, sort_order)"
      " VALUES ($1, $2, $3, $4, $5::text[], $6, $7, $8)"
      " ON CONFLICT (id) DO UPDATE SET"
      "   track_id = EXCLUDED.track_id, title_en = EXCLUDED.title_en,"
      "   title_th = EXCLUDED.title_th, topic_ids = EXCLUDED.topic_ids,"
      "   min_difficulty = EXCLUDED.min_difficulty, max_difficulty = EXCLUDED.max_difficulty,"
      "   sort_order = EXCLUDED.sort_order",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto TaskBankService::list_tracks() -> Result<std::vector<TrackRecord>> {
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tracks_res = conn->exec(
      "SELECT id, title_en, title_th, sort_order FROM tracks ORDER BY sort_order ASC, id ASC");
  if (!tracks_res.has_value()) {
    return std::unexpected(tracks_res.error());
  }
  std::vector<TrackRecord> tracks;
  std::map<std::string, std::size_t> index_by_id;
  tracks.reserve(static_cast<std::size_t>(tracks_res->row_count()));
  for (int row = 0; row < tracks_res->row_count(); ++row) {
    auto order = parse_int32(tracks_res->text(row, 3));
    if (!order.has_value()) {
      return std::unexpected(order.error());
    }
    TrackRecord track{
        .id = std::string{tracks_res->text(row, 0)},
        .title_en = std::string{tracks_res->text(row, 1)},
        .title_th = std::string{tracks_res->text(row, 2)},
        .sort_order = *order,
        .stages = {},
    };
    index_by_id[track.id] = tracks.size();
    tracks.push_back(std::move(track));
  }

  auto stages_res = conn->exec(
      "SELECT id, track_id, title_en, title_th, topic_ids::text, min_difficulty, max_difficulty,"
      " sort_order FROM track_stages ORDER BY track_id ASC, sort_order ASC, id ASC");
  if (!stages_res.has_value()) {
    return std::unexpected(stages_res.error());
  }
  for (int row = 0; row < stages_res->row_count(); ++row) {
    auto min_d = parse_int32(stages_res->text(row, 5));
    auto max_d = parse_int32(stages_res->text(row, 6));
    auto order = parse_int32(stages_res->text(row, 7));
    if (!min_d.has_value()) {
      return std::unexpected(min_d.error());
    }
    if (!max_d.has_value()) {
      return std::unexpected(max_d.error());
    }
    if (!order.has_value()) {
      return std::unexpected(order.error());
    }
    const std::string track_id{stages_res->text(row, 1)};
    const auto it = index_by_id.find(track_id);
    if (it == index_by_id.end()) {
      continue;
    }
    tracks[it->second].stages.push_back(TrackStageRecord{
        .id = std::string{stages_res->text(row, 0)},
        .track_id = track_id,
        .title_en = std::string{stages_res->text(row, 2)},
        .title_th = std::string{stages_res->text(row, 3)},
        .topic_ids = decode_text_array(stages_res->text(row, 4)),
        .min_difficulty = *min_d,
        .max_difficulty = *max_d,
        .sort_order = *order,
    });
  }
  return tracks;
}

auto TaskBankService::import_git_task(const cms::authz::ActorContext& actor,
                                      const ImportGitTaskInput& input)
    -> Result<ImportGitTaskResult> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to import git tasks");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (is_blank(input.git_commit_sha)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "git_commit_sha is required for git_managed tasks"));
  }
  if (auto valid = validate_common_fields(CommonTaskFields{
          .task_id = input.task_id,
          .origin = input.origin,
          .task_kind = input.task_kind,
          .checker_kind = input.checker_kind,
          .title_en = input.title_en,
          .title_th = input.title_th,
          .difficulty = input.difficulty,
          .topic_ids = input.topic_ids,
          .time_limit_ms = input.time_limit_ms,
          .memory_used_limit_mb = input.memory_used_limit_mb,
          .memory_reserved_limit_mb = input.memory_reserved_limit_mb,
          .points = input.points,
          .allowed_languages = input.allowed_languages,
          .subtasks_json = input.subtasks_json,
          .archive_bucket = input.archive_bucket,
          .archive_key = input.archive_key,
          .archive_sha256 = input.archive_sha256,
          .archive_size_bytes = input.archive_size_bytes,
          .content_hash_sha256 = input.content_hash_sha256,
      });
      !valid.has_value()) {
    return std::unexpected(valid.error());
  }

  auto en_html = render_statement_html(input.statement_en_markdown);
  if (!en_html.has_value()) {
    return std::unexpected(en_html.error());
  }
  auto th_html = render_statement_html(input.statement_th_markdown);
  if (!th_html.has_value()) {
    return std::unexpected(th_html.error());
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }

  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  const std::string digest = "ImportGitTask\n" + input.task_id + "\n" + input.git_commit_sha +
                             "\n" + input.title_en + "\n" + input.title_th + "\n" +
                             std::to_string(input.difficulty) + "\n" + input.content_hash_sha256;
  auto claim = detail::claim_idempotency(*tx, actor, "ImportGitTask", input.idempotency_key,
                                         digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    auto parsed = parse_version_resource(claim->resource_id);
    if (!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return ImportGitTaskResult{
        .task_id = parsed->task_id,
        .task_version = parsed->version,
        .unchanged = parsed->flag,
    };
  }

  if (auto locked = acquire_lock(*tx, "version", input.task_id); !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::array<cms::db::PgParam, 1> task_param{cms::db::PgParam::text(input.task_id)};
  auto latest = tx->exec_params(
      "SELECT task_version, ownership_mode, content_hash_sha256 FROM task_revisions"
      " WHERE task_id = $1 ORDER BY task_version DESC LIMIT 1 FOR UPDATE",
      task_param);
  if (!latest.has_value()) {
    return std::unexpected(latest.error());
  }
  std::int32_t next_version = 1;
  if (latest->row_count() > 0) {
    auto cur_ver = parse_int32(latest->text(0, 0));
    if (!cur_ver.has_value()) {
      return std::unexpected(cur_ver.error());
    }
    const std::string_view cur_mode = latest->text(0, 1);
    const std::string_view cur_hash = latest->text(0, 2);
    if (cur_mode == "platform_managed" && !input.force_override_platform) {
      return std::unexpected(Error::make(
          ErrorCode::conflict,
          "refusing to overwrite platform_managed task without force_override_platform"));
    }
    if (cur_mode == "git_managed" && cur_hash == input.content_hash_sha256) {
      if (auto finished = detail::finish_idempotency(
              *tx, *claim, version_resource(input.task_id, *cur_ver, true));
          !finished.has_value()) {
        return std::unexpected(finished.error());
      }
      if (auto committed = tx->commit(); !committed.has_value()) {
        return std::unexpected(committed.error());
      }
      return ImportGitTaskResult{
          .task_id = input.task_id,
          .task_version = *cur_ver,
          .unchanged = true,
      };
    }
    next_version = *cur_ver + 1;
  }

  const std::array<cms::db::PgParam, 25> insert_params{
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::int32(next_version),
      cms::db::PgParam::text("git_managed"),
      cms::db::PgParam::text(input.git_commit_sha),
      cms::db::PgParam::text(input.origin),
      cms::db::PgParam::text(input.task_kind),
      cms::db::PgParam::text(input.checker_kind),
      cms::db::PgParam::text(input.title_en),
      cms::db::PgParam::text(input.title_th),
      cms::db::PgParam::int32(input.difficulty),
      cms::db::PgParam::text(encode_text_array(input.topic_ids)),
      cms::db::PgParam::int32(input.time_limit_ms),
      cms::db::PgParam::int32(input.memory_used_limit_mb),
      cms::db::PgParam::int32(input.memory_reserved_limit_mb),
      cms::db::PgParam::int32(input.points),
      cms::db::PgParam::text(encode_text_array(input.allowed_languages)),
      cms::db::PgParam::text(input.subtasks_json),
      cms::db::PgParam::text(*en_html),
      cms::db::PgParam::text(*th_html),
      cms::db::PgParam::text(input.examples_json),
      cms::db::PgParam::text(input.starter_source),
      cms::db::PgParam::text(input.archive_bucket),
      cms::db::PgParam::text(input.archive_key),
      cms::db::PgParam::text(input.archive_sha256),
      cms::db::PgParam::int64(input.archive_size_bytes),
  };
  std::vector<cms::db::PgParam> all_params(insert_params.begin(), insert_params.end());
  all_params.push_back(cms::db::PgParam::text(input.content_hash_sha256));

  auto inserted = tx->exec_params(
      "INSERT INTO task_revisions ("
      "  task_id, task_version, ownership_mode, git_commit_sha, origin, task_kind, checker_kind,"
      "  title_en, title_th, difficulty, topic_ids, time_limit_ms, memory_used_limit_mb,"
      "  memory_reserved_limit_mb, points, allowed_languages, subtasks_json,"
      "  statement_en_html, statement_th_html, examples_json, starter_source,"
      "  archive_bucket, archive_key, archive_sha256, archive_size_bytes, content_hash_sha256"
      ") VALUES ("
      "  $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11::text[], $12, $13, $14, $15,"
      "  $16::text[], $17::jsonb, $18, $19, $20::jsonb, $21, $22, $23, $24, $25::bigint, $26"
      ")",
      all_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  const std::array<TaskTranslationRecord, 2> legacy_translations{{
      {.locale_tag = "en", .title = input.title_en, .statement_html = *en_html},
      {.locale_tag = "th", .title = input.title_th, .statement_html = *th_html},
  }};
  if (auto tr_ok = insert_revision_translations(*tx, input.task_id, next_version,
                                                legacy_translations);
      !tr_ok.has_value()) {
    return std::unexpected(tr_ok.error());
  }
  if (auto finished = detail::finish_idempotency(
          *tx, *claim, version_resource(input.task_id, next_version, false));
      !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return ImportGitTaskResult{
      .task_id = input.task_id,
      .task_version = next_version,
      .unchanged = false,
  };
}

auto TaskBankService::upsert_draft_revision(const cms::authz::ActorContext& actor,
                                            const DraftRevisionInput& input)
    -> Result<TaskRevision> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to create draft revisions");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  std::set<std::string> seen_locales;
  std::map<std::string, TaskTranslationRecord> merged_translations;
  std::string title_en = input.title_en;
  std::string title_th = input.title_th;
  std::string en_html;
  std::string th_html;
  std::string translation_digest;

  for (const auto& tr : input.translations) {
    if (!is_valid_locale_tag(tr.locale_tag)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "invalid BCP-47 locale_tag: " + tr.locale_tag));
    }
    if (is_blank(tr.title)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "translation title must be non-empty for " +
                                             tr.locale_tag));
    }
    if (!seen_locales.insert(tr.locale_tag).second) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "duplicate translation locale_tag: " + tr.locale_tag));
    }
    auto rendered = render_statement_html(tr.statement_markdown);
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    if (tr.locale_tag == "en" && is_blank(title_en)) {
      title_en = tr.title;
      en_html = *rendered;
    } else if (tr.locale_tag == "th" && is_blank(title_th)) {
      title_th = tr.title;
      th_html = *rendered;
    }
    merged_translations.emplace(
        tr.locale_tag, TaskTranslationRecord{
                           .locale_tag = tr.locale_tag,
                           .title = tr.title,
                           .statement_html = std::move(*rendered),
                       });
  }

  if (auto valid = validate_common_fields(CommonTaskFields{
          .task_id = input.task_id,
          .origin = input.origin,
          .task_kind = input.task_kind,
          .checker_kind = input.checker_kind,
          .title_en = title_en,
          .title_th = title_th,
          .difficulty = input.difficulty,
          .topic_ids = input.topic_ids,
          .time_limit_ms = input.time_limit_ms,
          .memory_used_limit_mb = input.memory_used_limit_mb,
          .memory_reserved_limit_mb = input.memory_reserved_limit_mb,
          .points = input.points,
          .allowed_languages = input.allowed_languages,
          .subtasks_json = input.subtasks_json,
          .archive_bucket = input.archive_bucket,
          .archive_key = input.archive_key,
          .archive_sha256 = input.archive_sha256,
          .archive_size_bytes = input.archive_size_bytes,
          .content_hash_sha256 = input.content_hash_sha256,
          .allow_empty_legacy_titles = !merged_translations.empty(),
      });
      !valid.has_value()) {
    return std::unexpected(valid.error());
  }

  if (en_html.empty() && !input.statement_en_markdown.empty()) {
    auto rendered = render_statement_html(input.statement_en_markdown);
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    en_html = std::move(*rendered);
  }
  if (th_html.empty() && !input.statement_th_markdown.empty()) {
    auto rendered = render_statement_html(input.statement_th_markdown);
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    th_html = std::move(*rendered);
  }
  if (!is_blank(title_en) && !merged_translations.contains("en")) {
    merged_translations.emplace(
        "en", TaskTranslationRecord{.locale_tag = "en", .title = title_en, .statement_html = en_html});
  }
  if (!is_blank(title_th) && !merged_translations.contains("th")) {
    merged_translations.emplace(
        "th", TaskTranslationRecord{.locale_tag = "th", .title = title_th, .statement_html = th_html});
  }
  std::vector<TaskTranslationRecord> translation_rows;
  translation_rows.reserve(merged_translations.size());
  for (const auto& [tag, rec] : merged_translations) {
    translation_digest.push_back('\n');
    translation_digest.append(tag);
    translation_digest.push_back('=');
    translation_digest.append(rec.title);
    translation_digest.push_back(':');
    translation_digest.append(std::to_string(rec.statement_html.size()));
    translation_rows.push_back(rec);
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }

  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  const std::string digest = "UpsertDraftRevision\n" + input.task_id + "\n" + title_en + "\n" +
                             title_th + "\n" + std::to_string(input.difficulty) + "\n" +
                             input.content_hash_sha256 + translation_digest;
  auto claim = detail::claim_idempotency(*tx, actor, "UpsertDraftRevision", input.idempotency_key,
                                         digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    auto parsed = parse_version_resource(claim->resource_id);
    if (!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    const std::array<cms::db::PgParam, 2> replay_params{
        cms::db::PgParam::text(parsed->task_id),
        cms::db::PgParam::int32(parsed->version),
    };
    auto replayed = tx->exec_params("SELECT " + std::string{TASK_REVISION_COLUMNS} +
                                        " FROM task_revisions WHERE task_id = $1 AND task_version = $2",
                                    replay_params);
    if (!replayed.has_value()) {
      return std::unexpected(replayed.error());
    }
    if (replayed->row_count() == 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "idempotent draft revision no longer exists"));
    }
    auto rev = read_task_revision(*replayed, 0);
    if (!rev.has_value()) {
      return std::unexpected(rev.error());
    }
    auto translations = load_revision_translations_tx(*tx, rev->task_id, rev->task_version);
    if (!translations.has_value()) {
      return std::unexpected(translations.error());
    }
    rev->translations = std::move(*translations);
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return rev;
  }

  if (auto locked = acquire_lock(*tx, "version", input.task_id); !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::array<cms::db::PgParam, 1> task_param{cms::db::PgParam::text(input.task_id)};
  auto max_res = tx->exec_params(
      "SELECT COALESCE(MAX(task_version), 0) FROM task_revisions WHERE task_id = $1", task_param);
  if (!max_res.has_value()) {
    return std::unexpected(max_res.error());
  }
  auto cur_ver = parse_int32(max_res->text(0, 0));
  if (!cur_ver.has_value()) {
    return std::unexpected(cur_ver.error());
  }
  const std::int32_t next_version = *cur_ver + 1;

  const std::array<cms::db::PgParam, 25> base_params{
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::int32(next_version),
      cms::db::PgParam::text("platform_managed"),
      cms::db::PgParam::null(),
      cms::db::PgParam::text(input.origin),
      cms::db::PgParam::text(input.task_kind),
      cms::db::PgParam::text(input.checker_kind),
      cms::db::PgParam::text(title_en),
      cms::db::PgParam::text(title_th),
      cms::db::PgParam::int32(input.difficulty),
      cms::db::PgParam::text(encode_text_array(input.topic_ids)),
      cms::db::PgParam::int32(input.time_limit_ms),
      cms::db::PgParam::int32(input.memory_used_limit_mb),
      cms::db::PgParam::int32(input.memory_reserved_limit_mb),
      cms::db::PgParam::int32(input.points),
      cms::db::PgParam::text(encode_text_array(input.allowed_languages)),
      cms::db::PgParam::text(input.subtasks_json),
      cms::db::PgParam::text(en_html),
      cms::db::PgParam::text(th_html),
      cms::db::PgParam::text(input.examples_json),
      cms::db::PgParam::text(input.starter_source),
      cms::db::PgParam::text(input.archive_bucket),
      cms::db::PgParam::text(input.archive_key),
      cms::db::PgParam::text(input.archive_sha256),
      cms::db::PgParam::int64(input.archive_size_bytes),
  };
  std::vector<cms::db::PgParam> all_params(base_params.begin(), base_params.end());
  all_params.push_back(cms::db::PgParam::text(input.content_hash_sha256));

  const std::string sql =
      "INSERT INTO task_revisions ("
      "  task_id, task_version, ownership_mode, git_commit_sha, origin, task_kind, checker_kind,"
      "  title_en, title_th, difficulty, topic_ids, time_limit_ms, memory_used_limit_mb,"
      "  memory_reserved_limit_mb, points, allowed_languages, subtasks_json,"
      "  statement_en_html, statement_th_html, examples_json, starter_source,"
      "  archive_bucket, archive_key, archive_sha256, archive_size_bytes, content_hash_sha256"
      ") VALUES ("
      "  $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11::text[], $12, $13, $14, $15,"
      "  $16::text[], $17::jsonb, $18, $19, $20::jsonb, $21, $22, $23, $24, $25::bigint, $26"
      ") RETURNING " +
      std::string{TASK_REVISION_COLUMNS};
  auto inserted = tx->exec_params(sql, all_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  auto rev = read_task_revision(*inserted, 0);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  if (auto tr_ok = insert_revision_translations(*tx, rev->task_id, rev->task_version,
                                                translation_rows);
      !tr_ok.has_value()) {
    return std::unexpected(tr_ok.error());
  }
  rev->translations = std::move(translation_rows);
  if (auto finished = detail::finish_idempotency(
          *tx, *claim, version_resource(input.task_id, next_version, false));
      !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return rev;
}

auto TaskBankService::record_certification(const cms::authz::ActorContext& actor,
                                           const RecordCertificationInput& input)
    -> Result<RecordCertificationResult> {
  if (!cms::authz::can_certify_task(actor)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "only verified judge or generator service actors with content:publish may certify tasks"));
  }
  if (input.outcome != "verified" && input.outcome != "failed") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "certification outcome must be verified or failed"));
  }
  if (is_blank(input.task_id) || input.task_version <= 0 || is_blank(input.commit_id) ||
      is_blank(input.judge_run_id) || !is_json_array_shape(input.checks_json)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "invalid certification record fields"));
  }
  auto cert_id = generate_uuid_v7();
  if (!cert_id.has_value()) {
    return std::unexpected(cert_id.error());
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }

  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }

  const std::string digest = "RecordCertification\n" + input.task_id + "\n" +
                             std::to_string(input.task_version) + "\n" + input.outcome + "\n" +
                             input.commit_id + "\n" + input.judge_run_id;
  auto claim = detail::claim_idempotency(*tx, actor, "RecordCertification",
                                         input.idempotency_key, digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    const std::array<cms::db::PgParam, 1> replay_params{
        cms::db::PgParam::text(claim->resource_id),
    };
    auto replayed = tx->exec_params(
        "SELECT outcome FROM certification_records WHERE id = $1::uuid", replay_params);
    if (!replayed.has_value()) {
      return std::unexpected(replayed.error());
    }
    if (replayed->row_count() == 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "idempotent certification record no longer exists"));
    }
    RecordCertificationResult out{
        .certification_id = claim->resource_id,
        .outcome = std::string{replayed->text(0, 0)},
    };
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return out;
  }

  const std::array<cms::db::PgParam, 8> cert_params{
      cms::db::PgParam::text(*cert_id),
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::int32(input.task_version),
      cms::db::PgParam::text(input.outcome),
      cms::db::PgParam::text(input.commit_id),
      cms::db::PgParam::text(input.judge_run_id),
      cms::db::PgParam::text(input.checks_json),
      cms::db::PgParam::text(input.evidence_json.empty() ? "{}" : input.evidence_json),
  };
  auto inserted = tx->exec_params(
      "INSERT INTO certification_records ("
      "  id, task_id, task_version, outcome, commit_id, judge_run_id, checks_json, evidence_json"
      ") VALUES ($1::uuid, $2, $3, $4, $5, $6, $7::jsonb, $8::jsonb)",
      cert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }

  const std::array<cms::db::PgParam, 2> task_params{
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::int32(input.task_version),
  };
  const std::string_view update_sql =
      input.outcome == "verified"
          ? "UPDATE task_revisions SET status = 'certified', certification_outcome = 'verified'"
            " WHERE task_id = $1 AND task_version = $2"
          : "UPDATE task_revisions SET certification_outcome = 'failed'"
            " WHERE task_id = $1 AND task_version = $2";
  auto updated = tx->exec_params(update_sql, task_params);
  if (!updated.has_value()) {
    return std::unexpected(updated.error());
  }
  if (auto finished = detail::finish_idempotency(*tx, *claim, *cert_id); !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return RecordCertificationResult{
      .certification_id = std::move(*cert_id),
      .outcome = input.outcome,
  };
}

auto TaskBankService::approve_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                                   std::int32_t task_version, std::string_view idempotency_key)
    -> Result<ApproveTaskResult> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_publish,
                            "content:publish is required to approve tasks");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (!is_uuid(actor.principal_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "approver principal_id must be a UUID"));
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  const std::string digest = "ApproveTask\n" + std::string{task_id} + "\n" +
                             std::to_string(task_version);
  auto claim = detail::claim_idempotency(*tx, actor, "ApproveTask", idempotency_key, digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  const std::array<cms::db::PgParam, 2> lookup_params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  const auto read_approval = [&]() -> Result<ApproveTaskResult> {
    auto existing = tx->exec_params(
        "SELECT approved_at::text FROM task_revisions"
        " WHERE task_id = $1 AND task_version = $2 AND approved_at IS NOT NULL",
        lookup_params);
    if (!existing.has_value()) {
      return std::unexpected(existing.error());
    }
    if (existing->row_count() == 0) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "idempotent approval no longer exists"));
    }
    return ApproveTaskResult{
        .approved = true,
        .approved_at = std::string{existing->text(0, 0)},
    };
  };
  if (claim->is_replay) {
    auto approval = read_approval();
    if (!approval.has_value()) {
      return std::unexpected(approval.error());
    }
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return *approval;
  }
  const std::array<cms::db::PgParam, 3> params{
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  auto res = tx->exec_params(
      "UPDATE task_revisions SET approved_by_principal_id = $1::uuid, approved_at = now()"
      " WHERE task_id = $2 AND task_version = $3"
      " RETURNING approved_at::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "task revision not found"));
  }
  if (auto finished = detail::finish_idempotency(
          *tx, *claim, version_resource(task_id, task_version, true));
      !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return ApproveTaskResult{
      .approved = true,
      .approved_at = std::string{res->text(0, 0)},
  };
}

auto TaskBankService::publish_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                                   std::int32_t task_version, std::string_view request_id,
                                   std::string_view traceparent,
                                   std::string_view idempotency_key) -> Result<PublishTaskResult> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_publish,
                            "content:publish is required to publish tasks");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  if (auto locked = acquire_lock(*tx, "publish", task_id); !locked.has_value()) {
    return std::unexpected(locked.error());
  }
  const std::string digest = "PublishTask\n" + std::string{task_id} + "\n" +
                             std::to_string(task_version);
  auto claim = detail::claim_idempotency(*tx, actor, "PublishTask", idempotency_key, digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return replay_published_tx(*tx, task_id, task_version);
  }
  const std::array<cms::db::PgParam, 2> params{
      cms::db::PgParam::text(task_id),
      cms::db::PgParam::int32(task_version),
  };
  auto res = tx->exec_params(
      "UPDATE task_revisions SET status = 'published', published_at = now()"
      " WHERE task_id = $1 AND task_version = $2 AND status = 'certified'"
      " RETURNING ownership_mode, content_hash_sha256, published_at::text,"
      "           floor(extract(epoch from published_at))::bigint::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return replay_published_tx(*tx, task_id, task_version);
  }
  const std::string ownership_mode{res->text(0, 0)};
  const std::string content_hash{res->text(0, 1)};
  const std::string published_at{res->text(0, 2)};
  auto epoch = parse_int64(res->text(0, 3));
  if (!epoch.has_value()) {
    return std::unexpected(epoch.error());
  }

  auto event_id = generate_uuid_v7();
  if (!event_id.has_value()) {
    return std::unexpected(event_id.error());
  }
  cms::db::OutboxRecord record;
  record.id = *event_id;
  record.aggregate_type = "task_revision";
  record.aggregate_id = std::string{task_id} + "@" + std::to_string(task_version);
  record.subject = std::string{TASK_PUBLISHED_SUBJECT};
  record.payload_proto_type = std::string{TASK_PUBLISHED_PROTO_TYPE};
  record.payload_bytes =
      encode_task_published_event(task_id, task_version, ownership_mode, content_hash, *epoch);
  record.request_id = std::string{request_id};
  record.traceparent = std::string{traceparent};

  auto enqueued = cms::db::OutboxStore::enqueue(*tx, record);
  if (!enqueued.has_value()) {
    return std::unexpected(enqueued.error());
  }
  if (auto finished = detail::finish_idempotency(
          *tx, *claim, version_resource(task_id, task_version, true));
      !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return PublishTaskResult{
      .status = "published",
      .published_at = published_at,
      .outbox_event_id = std::move(*enqueued),
  };
}

auto TaskBankService::set_visibility_grant(const cms::authz::ActorContext& actor,
                                           const VisibilityGrantInput& input)
    -> Result<std::string> {
  if (auto auth = check_cap(actor, cms::authz::Capability::content_write,
                            "content:write is required to modify visibility grants");
      !auth.has_value()) {
    return std::unexpected(auth.error());
  }
  if (!is_uuid(actor.principal_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "granted_by principal_id must be a UUID"));
  }
  if (input.scope_kind != "public" && input.scope_kind != "organization" &&
      input.scope_kind != "classroom" && input.scope_kind != "principal") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid scope_kind"));
  }
  if (is_blank(input.task_id) || (input.scope_kind != "public" && is_blank(input.scope_id))) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "task_id and scope_id are required"));
  }
  auto grant_id = generate_uuid_v7();
  if (!grant_id.has_value()) {
    return std::unexpected(grant_id.error());
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  const std::string digest = "SetVisibilityGrant\n" + input.task_id + "\n" + input.scope_kind +
                             "\n" + input.scope_id + "\n" + (input.allow ? "1" : "0");
  auto claim =
      detail::claim_idempotency(*tx, actor, "SetVisibilityGrant", input.idempotency_key, digest);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return claim->resource_id;
  }
  const std::string scope_id = input.scope_kind == "public" ? "*" : input.scope_id;
  const std::array<cms::db::PgParam, 6> params{
      cms::db::PgParam::text(*grant_id),
      cms::db::PgParam::text(input.task_id),
      cms::db::PgParam::text(input.scope_kind),
      cms::db::PgParam::text(scope_id),
      cms::db::PgParam::text(input.allow ? "true" : "false"),
      cms::db::PgParam::text(actor.principal_id),
  };
  auto res = tx->exec_params(
      "INSERT INTO task_visibility_grants (id, task_id, scope_kind, scope_id, allow,"
      " granted_by_principal_id) VALUES ($1::uuid, $2, $3, $4, $5::boolean, $6::uuid)"
      " ON CONFLICT (task_id, scope_kind, scope_id) DO UPDATE SET"
      "   allow = EXCLUDED.allow, granted_by_principal_id = EXCLUDED.granted_by_principal_id"
      " RETURNING id::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  std::string stored_grant_id{res->text(0, 0)};
  if (auto finished = detail::finish_idempotency(*tx, *claim, stored_grant_id);
      !finished.has_value()) {
    return std::unexpected(finished.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return stored_grant_id;
}

auto TaskBankService::check_task_access(const cms::authz::ActorContext& actor,
                                        std::string_view task_id,
                                        std::span<const std::string> classroom_ids)
    -> Result<TaskAccessResult> {
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  return check_access_conn(*conn, actor, task_id, classroom_ids);
}

auto TaskBankService::get_task(const cms::authz::ActorContext& actor, std::string_view task_id,
                               std::int32_t task_version,
                               std::span<const std::string> classroom_ids) -> Result<TaskRevision> {
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto access = check_access_conn(*conn, actor, task_id, classroom_ids);
  if (!access.has_value()) {
    return std::unexpected(access.error());
  }
  if (!access->allowed) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, access->reason));
  }
  const bool can_preview_drafts = actor.effective_caps.has(cms::authz::Capability::content_write);
  const std::string_view visibility_filter =
      can_preview_drafts ? "" : " AND status = 'published' AND certification_outcome = 'verified'";
  cms::Result<cms::db::PgResult> res = std::unexpected(Error::make(ErrorCode::internal, "unset"));
  if (task_version > 0) {
    const std::array<cms::db::PgParam, 2> params{
        cms::db::PgParam::text(task_id),
        cms::db::PgParam::int32(task_version),
    };
    const std::string sql = "SELECT " + std::string{TASK_REVISION_COLUMNS} +
                            " FROM task_revisions WHERE task_id = $1 AND task_version = $2" +
                            std::string{visibility_filter};
    res = conn->exec_params(sql, params);
  } else {
    const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(task_id)};
    const std::string sql = "SELECT " + std::string{TASK_REVISION_COLUMNS} +
                            " FROM task_revisions WHERE task_id = $1" + std::string{visibility_filter} +
                            " ORDER BY task_version DESC LIMIT 1";
    res = conn->exec_params(sql, params);
  }
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "task not found"));
  }
  auto rev = read_task_revision(*res, 0);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  auto translations = load_revision_translations(*conn, rev->task_id, rev->task_version);
  if (!translations.has_value()) {
    return std::unexpected(translations.error());
  }
  rev->translations = std::move(*translations);
  return rev;
}

namespace {

struct ResolvedTaskFilters {
  std::vector<std::string> topic_ids;
  std::int32_t min_difficulty{800};
  std::int32_t max_difficulty{3500};
};

auto resolve_task_filters(cms::db::PgConnection& conn, const ListVisibleTasksFilter& filter)
    -> Result<ResolvedTaskFilters> {
  ResolvedTaskFilters resolved{filter.topic_ids,
                               filter.min_difficulty > 0 ? filter.min_difficulty : 800,
                               filter.max_difficulty > 0 ? filter.max_difficulty : 3500};
  if (filter.stage_id.empty()) {
    return resolved;
  }
  const std::array<cms::db::PgParam, 2> stage_params{
      cms::db::PgParam::text(filter.track_id),
      cms::db::PgParam::text(filter.stage_id),
  };
  auto stage_res = conn.exec_params(
      "SELECT topic_ids::text, min_difficulty, max_difficulty FROM track_stages"
      " WHERE id = $2 AND ($1 = '' OR track_id = $1)",
      stage_params);
  if (!stage_res.has_value()) {
    return std::unexpected(stage_res.error());
  }
  if (stage_res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "track stage not found"));
  }
  if (resolved.topic_ids.empty()) {
    resolved.topic_ids = decode_text_array(stage_res->text(0, 0));
  }
  auto s_min = parse_int32(stage_res->text(0, 1));
  auto s_max = parse_int32(stage_res->text(0, 2));
  if (!s_min.has_value()) {
    return std::unexpected(s_min.error());
  }
  if (!s_max.has_value()) {
    return std::unexpected(s_max.error());
  }
  if (filter.min_difficulty <= 0) {
    resolved.min_difficulty = *s_min;
  }
  if (filter.max_difficulty <= 0) {
    resolved.max_difficulty = *s_max;
  }
  return resolved;
}

auto read_task_summary(const cms::db::PgResult& res, int row) -> Result<TaskSummary> {
  auto ver = parse_int32(res.text(row, 1));
  auto diff = parse_int32(res.text(row, 4));
  auto pts = parse_int32(res.text(row, 10));
  if (!ver.has_value()) {
    return std::unexpected(ver.error());
  }
  if (!diff.has_value()) {
    return std::unexpected(diff.error());
  }
  if (!pts.has_value()) {
    return std::unexpected(pts.error());
  }
  const std::string_view solved = res.text(row, 12);
  return TaskSummary{
      .task_id = std::string{res.text(row, 0)},
      .task_version = *ver,
      .title_en = std::string{res.text(row, 2)},
      .title_th = std::string{res.text(row, 3)},
      .difficulty = *diff,
      .topic_ids = decode_text_array(res.text(row, 5)),
      .task_kind = std::string{res.text(row, 6)},
      .ownership_mode = std::string{res.text(row, 7)},
      .status = std::string{res.text(row, 8)},
      .certification_outcome = std::string{res.text(row, 9)},
      .points = *pts,
      .is_solved = solved == "t" || solved == "true",
      .titles = {},
  };
}

constexpr std::string_view TASK_LIST_SQL =
    "WITH latest AS ("
    "  SELECT DISTINCT ON (task_id)"
    "    task_id, task_version, title_en, title_th, difficulty, topic_ids,"
    "    task_kind, ownership_mode, status, certification_outcome, points"
    "  FROM task_revisions"
    "  WHERE $10::text = 't' OR (status = 'published' AND certification_outcome = 'verified')"
    "  ORDER BY task_id, task_version DESC"
    ")"
    " SELECT l.task_id, l.task_version, l.title_en, l.title_th, l.difficulty,"
    "        l.topic_ids::text, l.task_kind, l.ownership_mode, l.status,"
    "        l.certification_outcome, l.points, count(*) OVER()::bigint::text,"
    "        CASE WHEN $11 = '' THEN false ELSE EXISTS ("
    "          SELECT 1 FROM user_solved_tasks s"
    "          WHERE s.principal_id = NULLIF($11, '')::uuid AND s.task_id = l.task_id"
    "        ) END AS is_solved"
    " FROM latest l"
    " WHERE l.difficulty BETWEEN $5 AND $6"
    "   AND ($7 = '' OR l.status = $7)"
    "   AND ($10::text = 't' OR (l.status = 'published' AND l.certification_outcome = 'verified'))"
    "   AND (cardinality($4::text[]) = 0 OR l.topic_ids && $4::text[])"
    "   AND ($12 = '' OR position(lower($12) in lower(l.title_en)) > 0"
    "        OR position(lower($12) in lower(l.title_th)) > 0"
    "        OR position(lower($12) in lower(l.task_id)) > 0"
    "        OR EXISTS ("
    "          SELECT 1 FROM task_revision_translations tr"
    "          WHERE tr.task_id = l.task_id AND tr.task_version = l.task_version"
    "            AND position(lower($12) in lower(tr.title)) > 0))"
    "   AND ($13 = '' OR EXISTS ("
    "        SELECT 1 FROM track_stages s WHERE s.track_id = $13"
    "          AND l.topic_ids && s.topic_ids"
    "          AND l.difficulty BETWEEN s.min_difficulty AND s.max_difficulty))"
    "   AND EXISTS ("
    "     SELECT 1 FROM task_visibility_grants g"
    "     WHERE g.task_id = l.task_id AND g.allow = true AND ("
    "       g.scope_kind = 'public' OR"
    "       (g.scope_kind = 'organization' AND g.scope_id = ANY($2::text[])) OR"
    "       (g.scope_kind = 'classroom' AND g.scope_id = ANY($3::text[])) OR"
    "       (g.scope_kind = 'principal' AND g.scope_id = $1)"
    "     )"
    "   )"
    "   AND NOT EXISTS ("
    "     SELECT 1 FROM task_visibility_grants g"
    "     WHERE g.task_id = l.task_id AND g.allow = false AND ("
    "       g.scope_kind = 'public' OR"
    "       (g.scope_kind = 'organization' AND g.scope_id = ANY($2::text[])) OR"
    "       (g.scope_kind = 'classroom' AND g.scope_id = ANY($3::text[])) OR"
    "       (g.scope_kind = 'principal' AND g.scope_id = $1)"
    "     )"
    "   )"
    " ORDER BY l.difficulty ASC, l.task_id ASC"
    " LIMIT $8 OFFSET $9";

}  // namespace

auto TaskBankService::list_visible_tasks_page(const cms::authz::ActorContext& actor,
                                              const ListVisibleTasksFilter& filter)
    -> Result<TaskListPage> {
  if (actor.kind == cms::authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "unauthenticated actor cannot list tasks"));
  }
  if (!filter.principal_id.empty() && !is_uuid(filter.principal_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "principal_id filter must be a UUID"));
  }
  if (!filter.locale_tag.empty() && !is_valid_locale_tag(filter.locale_tag)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid BCP-47 locale_tag"));
  }
  if (!pool_) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "bank pool is null"));
  }
  auto conn = pool_->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto resolved = resolve_task_filters(*conn, filter);
  if (!resolved.has_value()) {
    return std::unexpected(resolved.error());
  }
  auto rooms = narrow_classrooms(actor, filter.classroom_ids);
  if (!rooms.has_value()) {
    return std::unexpected(rooms.error());
  }
  const bool can_preview_drafts = actor.effective_caps.has(cms::authz::Capability::content_write);
  const std::int32_t page_size = std::clamp(filter.page_size > 0 ? filter.page_size : 50, 1, 200);
  const std::int32_t offset = std::max(filter.offset, 0);
  const std::array<cms::db::PgParam, 13> params{
      cms::db::PgParam::text(actor.principal_id),
      cms::db::PgParam::text(encode_text_array(actor.org_memberships)),
      cms::db::PgParam::text(encode_text_array(*rooms)),
      cms::db::PgParam::text(encode_text_array(resolved->topic_ids)),
      cms::db::PgParam::int32(resolved->min_difficulty),
      cms::db::PgParam::int32(resolved->max_difficulty),
      cms::db::PgParam::text(filter.status),
      cms::db::PgParam::int32(page_size),
      cms::db::PgParam::int32(offset),
      cms::db::PgParam::text(can_preview_drafts ? "t" : "f"),
      cms::db::PgParam::text(filter.principal_id),
      cms::db::PgParam::text(filter.search),
      cms::db::PgParam::text(filter.track_id),
  };
  auto res = conn->exec_params(TASK_LIST_SQL, params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  TaskListPage page;
  page.tasks.reserve(static_cast<std::size_t>(res->row_count()));
  for (int row = 0; row < res->row_count(); ++row) {
    auto summary = read_task_summary(*res, row);
    if (!summary.has_value()) {
      return std::unexpected(summary.error());
    }
    page.tasks.push_back(std::move(*summary));
  }
  if (auto titles_ok = load_summary_titles(*conn, page.tasks); !titles_ok.has_value()) {
    return std::unexpected(titles_ok.error());
  }
  if (res->row_count() > 0) {
    auto total = parse_int64(res->text(0, 11));
    if (!total.has_value()) {
      return std::unexpected(total.error());
    }
    page.total = *total;
  }
  return page;
}

auto TaskBankService::list_visible_tasks(const cms::authz::ActorContext& actor,
                                         const ListVisibleTasksFilter& filter)
    -> Result<std::vector<TaskSummary>> {
  auto page = list_visible_tasks_page(actor, filter);
  if (!page.has_value()) {
    return std::unexpected(page.error());
  }
  return std::move(page->tasks);
}

}  // namespace cms::bank
