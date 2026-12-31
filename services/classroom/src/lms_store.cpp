#include <cms/classroom/lms_store.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

namespace cms::classroom {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
constexpr std::int64_t DEFAULT_IDEMPOTENCY_TTL_HOURS = 168;
constexpr std::size_t MAX_SLUG_BYTES = 64;
constexpr std::size_t MAX_IDEMPOTENCY_KEY_BYTES = 256;
constexpr std::size_t MAX_TASK_ID_BYTES = 128;
constexpr std::size_t MAX_TERM_LABEL_BYTES = 64;
constexpr std::size_t MAX_OIDC_DOMAIN_BYTES = 253;
constexpr std::size_t MAX_ORG_NAME_BYTES = 256;
constexpr std::size_t SHA256_HEX_LENGTH = 64;

constexpr std::array<std::string_view, 21> DROPPED_HTML_ELEMENTS{
    "applet", "base",   "button",   "embed",  "form",   "head",     "iframe",
    "input",  "link",   "math",     "meta",   "noscript", "object", "option",
    "script", "select", "style",    "svg",    "template", "textarea", "title",
};

constexpr std::array<std::string_view, 29> ALLOWED_HTML_ELEMENTS{
    "a",    "b",    "blockquote", "br",  "code",  "del",   "em",    "h1",  "h2",
    "h3",   "h4",   "h5",         "h6",  "hr",    "i",     "li",    "ol",  "p",
    "pre",  "s",    "span",       "strong", "table", "tbody", "td", "th", "thead",
    "tr",   "ul",
};

constexpr std::array<std::string_view, 9> VOID_HTML_ELEMENTS{
    "area", "base", "br", "col", "embed", "hr", "img", "input", "link",
};

auto to_lower_ascii(char ch) noexcept -> char {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<char>(ch - 'A' + 'a');
  }
  return ch;
}

auto lower_ascii(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    out.push_back(to_lower_ascii(ch));
  }
  return out;
}

auto is_ascii_space(char ch) noexcept -> bool {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

auto trim_ascii(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && is_ascii_space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && is_ascii_space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

auto is_nonempty_trimmed(std::string_view text) noexcept -> bool {
  return !trim_ascii(text).empty();
}

auto is_valid_slug(std::string_view slug) noexcept -> bool {
  if (slug.size() < 2 || slug.size() > MAX_SLUG_BYTES) {
    return false;
  }
  const auto is_alnum_lower = [](char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
  };
  if (!is_alnum_lower(slug.front())) {
    return false;
  }
  for (std::size_t i = 1; i < slug.size(); ++i) {
    if (!is_alnum_lower(slug[i]) && slug[i] != '-') {
      return false;
    }
  }
  return true;
}

auto has_nul(std::string_view text) noexcept -> bool {
  return text.find('\0') != std::string_view::npos;
}

auto sha256_hex(std::string_view text) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    out.push_back(HEX_DIGITS[(static_cast<unsigned int>(byte) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[byte & 0x0FU]);
  }
  return out;
}

auto is_tag_in(std::string_view tag, std::span<const std::string_view> list) noexcept -> bool {
  return std::find(list.begin(), list.end(), tag) != list.end();
}

auto is_allowed_html_element(std::string_view tag) noexcept -> bool {
  return is_tag_in(tag, ALLOWED_HTML_ELEMENTS);
}

auto is_dropped_html_element(std::string_view tag) noexcept -> bool {
  return is_tag_in(tag, DROPPED_HTML_ELEMENTS);
}

auto is_void_html_element(std::string_view tag) noexcept -> bool {
  return is_tag_in(tag, VOID_HTML_ELEMENTS) || tag == "meta";
}

auto escape_html_text(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    switch (ch) {
      case '&':
        out.append("&amp;");
        break;
      case '<':
        out.append("&lt;");
        break;
      case '>':
        out.append("&gt;");
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
  return out;
}

auto escape_html_attr(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    switch (ch) {
      case '&':
        out.append("&amp;");
        break;
      case '<':
        out.append("&lt;");
        break;
      case '>':
        out.append("&gt;");
        break;
      case '"':
        out.append("&quot;");
        break;
      case '\'':
        out.append("&#39;");
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
  return out;
}

auto decode_html_entities_basic(std::string_view input) -> std::string {
  std::string out;
  out.reserve(input.size());
  std::size_t i = 0;
  while (i < input.size()) {
    if (input[i] != '&') {
      out.push_back(input[i]);
      ++i;
      continue;
    }
    const auto semi = input.find(';', i + 1);
    if (semi == std::string_view::npos || semi - i > 12) {
      out.push_back(input[i]);
      ++i;
      continue;
    }
    const auto entity = input.substr(i + 1, semi - i - 1);
    std::uint32_t code = 0;
    bool parsed = false;
    if (entity.size() >= 2 && entity[0] == '#') {
      if (entity[1] == 'x' || entity[1] == 'X') {
        const auto digits = entity.substr(2);
        const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), code, 16);
        parsed = !digits.empty() && ec == std::errc{} && ptr == digits.data() + digits.size();
      } else {
        const auto digits = entity.substr(1);
        const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), code, 10);
        parsed = !digits.empty() && ec == std::errc{} && ptr == digits.data() + digits.size();
      }
    } else if (entity == "colon") {
      code = ':';
      parsed = true;
    } else if (entity == "tab") {
      code = '\t';
      parsed = true;
    } else if (entity == "newline") {
      code = '\n';
      parsed = true;
    } else if (entity == "amp") {
      code = '&';
      parsed = true;
    }
    if (parsed && code < 0x80U) {
      out.push_back(static_cast<char>(code));
      i = semi + 1;
      continue;
    }
    out.push_back(input[i]);
    ++i;
  }
  return out;
}

auto sanitize_href(std::string_view raw) -> std::optional<std::string> {
  if (raw.find_first_of("<>\"'\\") != std::string_view::npos) {
    return std::nullopt;
  }
  const std::string decoded = decode_html_entities_basic(raw);
  std::string compact;
  compact.reserve(decoded.size());
  for (const char ch : decoded) {
    const auto uch = static_cast<unsigned char>(ch);
    if (uch <= 0x20U || uch == 0x7FU) {
      if (uch == 0x09U || uch == 0x0AU || uch == 0x0DU) {
        continue;
      }
      if (uch != 0x20U) {
        return std::nullopt;
      }
      continue;
    }
    compact.push_back(to_lower_ascii(ch));
  }
  const std::string_view trimmed = trim_ascii(decoded);
  if (compact.empty()) {
    return std::nullopt;
  }
  if (compact.front() == '/') {
    if (compact.size() > 1 && (compact[1] == '/' || compact[1] == '\\')) {
      return std::nullopt;
    }
    return std::string{trimmed};
  }
  if (compact.front() == '#') {
    return std::string{trimmed};
  }
  if (compact.starts_with("https://") || compact.starts_with("http://") ||
      compact.starts_with("mailto:")) {
    return std::string{trimmed};
  }
  return std::nullopt;
}

auto extract_href_attribute(std::string_view attrs) -> std::optional<std::string> {
  std::size_t pos = 0;
  while (pos < attrs.size()) {
    while (pos < attrs.size() && is_ascii_space(attrs[pos])) {
      ++pos;
    }
    if (pos >= attrs.size() || attrs[pos] == '/') {
      break;
    }
    const std::size_t name_start = pos;
    while (pos < attrs.size() && !is_ascii_space(attrs[pos]) && attrs[pos] != '=' &&
           attrs[pos] != '/') {
      ++pos;
    }
    const std::string name = lower_ascii(attrs.substr(name_start, pos - name_start));
    while (pos < attrs.size() && is_ascii_space(attrs[pos])) {
      ++pos;
    }
    std::string_view value;
    if (pos < attrs.size() && attrs[pos] == '=') {
      ++pos;
      while (pos < attrs.size() && is_ascii_space(attrs[pos])) {
        ++pos;
      }
      if (pos < attrs.size() && (attrs[pos] == '"' || attrs[pos] == '\'')) {
        const char quote = attrs[pos++];
        const std::size_t val_start = pos;
        while (pos < attrs.size() && attrs[pos] != quote) {
          ++pos;
        }
        value = attrs.substr(val_start, pos - val_start);
        if (pos < attrs.size()) {
          ++pos;
        }
      } else {
        const std::size_t val_start = pos;
        while (pos < attrs.size() && !is_ascii_space(attrs[pos])) {
          ++pos;
        }
        value = attrs.substr(val_start, pos - val_start);
      }
    }
    if (name == "href") {
      return sanitize_href(value);
    }
  }
  return std::nullopt;
}

auto render_inline_markdown(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '`') {
      const auto end = text.find('`', i + 1);
      if (end != std::string_view::npos) {
        out.append("<code>");
        out.append(escape_html_text(text.substr(i + 1, end - i - 1)));
        out.append("</code>");
        i = end + 1;
        continue;
      }
    }
    if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*') {
      const auto end = text.find("**", i + 2);
      if (end != std::string_view::npos) {
        out.append("<strong>");
        out.append(escape_html_text(text.substr(i + 2, end - i - 2)));
        out.append("</strong>");
        i = end + 2;
        continue;
      }
    }
    if (text[i] == '*') {
      const auto end = text.find('*', i + 1);
      if (end != std::string_view::npos && end > i + 1) {
        out.append("<em>");
        out.append(escape_html_text(text.substr(i + 1, end - i - 1)));
        out.append("</em>");
        i = end + 1;
        continue;
      }
    }
    if (text[i] == '[') {
      const auto close_bracket = text.find(']', i + 1);
      if (close_bracket != std::string_view::npos && close_bracket + 1 < text.size() &&
          text[close_bracket + 1] == '(') {
        const auto close_paren = text.find(')', close_bracket + 2);
        if (close_paren != std::string_view::npos) {
          const auto label = text.substr(i + 1, close_bracket - i - 1);
          const auto url = text.substr(close_bracket + 2, close_paren - close_bracket - 2);
          const auto safe_url = sanitize_href(url);
          if (safe_url.has_value()) {
            out.append("<a href=\"");
            out.append(escape_html_attr(*safe_url));
            out.append("\" rel=\"noopener noreferrer\">");
            out.append(escape_html_text(label));
            out.append("</a>");
          } else {
            out.append(escape_html_text(label));
          }
          i = close_paren + 1;
          continue;
        }
      }
    }
    out.push_back(text[i]);
    ++i;
  }
  return out;
}

auto decode_idempotency_ref(std::string_view stored)
    -> std::pair<std::string_view, std::string_view> {
  if (stored.size() > SHA256_HEX_LENGTH + 1 && stored[SHA256_HEX_LENGTH] == ':') {
    return {stored.substr(0, SHA256_HEX_LENGTH), stored.substr(SHA256_HEX_LENGTH + 1)};
  }
  return {"", stored};
}

auto read_optional_int64(const db::PgResult& res, int row, int col) -> Result<std::optional<std::int64_t>> {
  if (res.is_null(row, col)) {
    return std::optional<std::int64_t>{std::nullopt};
  }
  auto parsed = parse_db_int64(res.text(row, col));
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return std::optional<std::int64_t>{*parsed};
}

auto read_optional_int32(const db::PgResult& res, int row, int col) -> Result<std::optional<std::int32_t>> {
  auto parsed = read_optional_int64(res, row, col);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (!parsed->has_value()) {
    return std::optional<std::int32_t>{std::nullopt};
  }
  return std::optional<std::int32_t>{static_cast<std::int32_t>(**parsed)};
}

auto decode_assignment_row(const db::PgResult& res, int row) -> Result<AssignmentRecord> {
  AssignmentRecord out;
  out.assignment_id = std::string{res.text(row, 0)};
  out.classroom_id = std::string{res.text(row, 1)};
  out.title = std::string{res.text(row, 2)};
  out.task_id = std::string{res.text(row, 3)};
  auto task_ver = parse_db_int64(res.text(row, 4));
  if (!task_ver.has_value()) {
    return std::unexpected(task_ver.error());
  }
  out.task_version = static_cast<std::int32_t>(*task_ver);
  auto mode = parse_scoring_mode(res.text(row, 5));
  if (!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  out.scoring_mode = *mode;
  auto open_at = read_optional_int64(res, row, 6);
  if (!open_at.has_value()) {
    return std::unexpected(open_at.error());
  }
  out.open_at_us = *open_at;
  auto due_at = read_optional_int64(res, row, 7);
  if (!due_at.has_value()) {
    return std::unexpected(due_at.error());
  }
  out.due_at_us = *due_at;
  auto policy = parse_late_policy(res.text(row, 8));
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  out.late_policy = *policy;
  auto penalty = parse_db_double(res.text(row, 9));
  if (!penalty.has_value()) {
    return std::unexpected(penalty.error());
  }
  out.late_penalty_percent_per_day = *penalty;
  auto window = read_optional_int32(res, row, 10);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  out.olympiad_window_seconds = *window;
  if (res.column_count() > 11) {
    auto max_score = parse_db_double(res.text(row, 11));
    if (!max_score.has_value()) {
      return std::unexpected(max_score.error());
    }
    out.max_score = *max_score;
  }
  if (res.column_count() > 12) {
    auto created = parse_db_int64(res.text(row, 12));
    if (!created.has_value()) {
      return std::unexpected(created.error());
    }
    out.created_at_us = *created;
  }
  return out;
}

auto load_classroom_org(db::PgTransaction& tx, std::string_view classroom_id) -> Result<ClassroomScope> {
  if (!is_uuid_text(classroom_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid classroom_id UUID"));
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(classroom_id)};
  auto res = tx.exec_params("SELECT id::text, organization_id::text FROM classrooms WHERE id = $1::uuid",
                            params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "classroom not found"));
  }
  return ClassroomScope{std::string{res->text(0, 0)}, std::string{res->text(0, 1)}};
}

auto load_member_role(db::PgTransaction& tx, std::string_view classroom_id,
                      std::string_view principal_id) -> Result<std::optional<ClassroomRole>> {
  if (!is_uuid_text(principal_id)) {
    return std::optional<ClassroomRole>{std::nullopt};
  }
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(classroom_id),
      db::PgParam::text(principal_id),
  };
  auto res = tx.exec_params(
      "SELECT role FROM classroom_members WHERE classroom_id = $1::uuid AND principal_id = $2::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::optional<ClassroomRole>{std::nullopt};
  }
  auto parsed = parse_role(res->text(0, 0));
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return std::optional<ClassroomRole>{*parsed};
}

}  // namespace

auto role_to_string(ClassroomRole role) noexcept -> std::string_view {
  switch (role) {
    case ClassroomRole::owner:
      return "owner";
    case ClassroomRole::teacher:
      return "teacher";
    case ClassroomRole::learner:
      return "learner";
  }
  return "";
}

auto parse_role(std::string_view text) -> Result<ClassroomRole> {
  const std::string lower = lower_ascii(trim_ascii(text));
  if (lower == "owner" || lower == "classroom_role_owner") {
    return ClassroomRole::owner;
  }
  if (lower == "teacher" || lower == "classroom_role_teacher") {
    return ClassroomRole::teacher;
  }
  if (lower == "learner" || lower == "classroom_role_learner") {
    return ClassroomRole::learner;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown classroom role"));
}

auto late_policy_to_string(LatePolicy policy) noexcept -> std::string_view {
  switch (policy) {
    case LatePolicy::disallow:
      return "disallow";
    case LatePolicy::allow_full:
      return "allow_full";
    case LatePolicy::penalty_per_day:
      return "penalty_per_day";
  }
  return "";
}

auto parse_late_policy(std::string_view text) -> Result<LatePolicy> {
  if (text == "disallow") {
    return LatePolicy::disallow;
  }
  if (text == "allow_full") {
    return LatePolicy::allow_full;
  }
  if (text == "penalty_per_day") {
    return LatePolicy::penalty_per_day;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown late policy"));
}

auto scoring_mode_to_string(ScoringMode mode) noexcept -> std::string_view {
  switch (mode) {
    case ScoringMode::best_per_subtask:
      return "best_per_subtask";
    case ScoringMode::best_single_submission:
      return "best_single_submission";
    case ScoringMode::binary:
      return "binary";
  }
  return "";
}

auto parse_scoring_mode(std::string_view text) -> Result<ScoringMode> {
  if (text == "best_per_subtask") {
    return ScoringMode::best_per_subtask;
  }
  if (text == "best_single_submission") {
    return ScoringMode::best_single_submission;
  }
  if (text == "binary") {
    return ScoringMode::binary;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown scoring mode"));
}

auto is_uuid_text(std::string_view text) noexcept -> bool {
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

auto new_uuid() -> Result<std::string> {
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  struct timespec ts{};
  std::uint64_t ms = 0;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    ms = static_cast<std::uint64_t>(ts.tv_sec) * 1000ULL +
         static_cast<std::uint64_t>(ts.tv_nsec / 1'000'000L);
  }
  raw[0] = static_cast<std::uint8_t>((ms >> 40U) & 0xFFU);
  raw[1] = static_cast<std::uint8_t>((ms >> 32U) & 0xFFU);
  raw[2] = static_cast<std::uint8_t>((ms >> 24U) & 0xFFU);
  raw[3] = static_cast<std::uint8_t>((ms >> 16U) & 0xFFU);
  raw[4] = static_cast<std::uint8_t>((ms >> 8U) & 0xFFU);
  raw[5] = static_cast<std::uint8_t>(ms & 0xFFU);
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x70U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);

  std::string out;
  out.reserve(36);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out.push_back('-');
    }
    out.push_back(HEX_DIGITS[(static_cast<unsigned int>(raw[i]) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[raw[i] & 0x0FU]);
  }
  return out;
}

auto advisory_key(std::string_view name) noexcept -> std::int64_t {
  constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
  constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;
  std::uint64_t hash = FNV_OFFSET;
  for (const char ch : name) {
    hash ^= static_cast<unsigned char>(ch);
    hash *= FNV_PRIME;
  }
  return static_cast<std::int64_t>(hash);
}

auto parse_db_int64(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed integer database column"));
  }
  return value;
}

auto parse_db_double(std::string_view text) -> Result<double> {
  double value = 0.0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || ec != std::errc{} || ptr != text.data() + text.size() || !std::isfinite(value)) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed float database column"));
  }
  return value;
}

auto format_double(double value) -> std::string {
  if (!std::isfinite(value)) {
    return "0";
  }
  std::array<char, 64> buf{};
  const auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value);
  if (ec != std::errc{}) {
    return "0";
  }
  return std::string(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
}

auto parse_pg_array(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (text.size() < 2 || text.front() != '{' || text.back() != '}') {
    return out;
  }
  const std::string_view inner = text.substr(1, text.size() - 2);
  if (inner.empty()) {
    return out;
  }
  std::size_t pos = 0;
  while (pos < inner.size()) {
    std::string item;
    if (inner[pos] == '"') {
      ++pos;
      while (pos < inner.size()) {
        const char ch = inner[pos++];
        if (ch == '\\' && pos < inner.size()) {
          item.push_back(inner[pos++]);
        } else if (ch == '"') {
          break;
        } else {
          item.push_back(ch);
        }
      }
      if (pos < inner.size() && inner[pos] == ',') {
        ++pos;
      }
    } else {
      const auto comma = inner.find(',', pos);
      if (comma == std::string_view::npos) {
        item.assign(inner.substr(pos));
        pos = inner.size();
      } else {
        item.assign(inner.substr(pos, comma - pos));
        pos = comma + 1;
      }
    }
    if (!item.empty()) {
      out.push_back(std::move(item));
    }
  }
  return out;
}

auto format_pg_array(std::span<const std::string> elements) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < elements.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.append(elements[i]);
  }
  out.push_back('}');
  return out;
}

auto resolve_page(const PageRequest& request) -> Result<PageWindow> {
  PageWindow window;
  if (request.page_size <= 0) {
    window.limit = DEFAULT_PAGE_SIZE;
  } else if (request.page_size > MAX_PAGE_SIZE) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "page_size exceeds maximum"));
  } else {
    window.limit = request.page_size;
  }
  if (!request.page_token.empty()) {
    constexpr std::string_view prefix = "off:";
    if (!request.page_token.starts_with(prefix)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed page_token"));
    }
    const std::string_view digits = std::string_view{request.page_token}.substr(prefix.size());
    std::int64_t offset = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), offset);
    if (digits.empty() || ec != std::errc{} || ptr != digits.data() + digits.size() || offset < 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed page_token"));
    }
    window.offset = offset;
  }
  return window;
}

auto make_page_info(const PageWindow& window, std::size_t fetched_rows) -> PageInfo {
  PageInfo info;
  if (fetched_rows > static_cast<std::size_t>(window.limit)) {
    info.has_more = true;
    info.next_page_token = "off:" + std::to_string(window.offset + window.limit);
  }
  return info;
}

auto parse_csv(std::string_view text, std::size_t max_records) -> Result<std::vector<CsvRecord>> {
  if (has_nul(text)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CSV contains NUL byte"));
  }
  if (text.starts_with("\xEF\xBB\xBF")) {
    text.remove_prefix(3);
  }
  std::vector<CsvRecord> records;
  std::size_t pos = 0;
  std::size_t record_number = 0;

  while (pos < text.size()) {
    if (text[pos] == '\r' || text[pos] == '\n') {
      if (text[pos] == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n') {
        pos += 2;
      } else {
        ++pos;
      }
      continue;
    }

    ++record_number;
    if (records.size() >= max_records) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "CSV exceeds record limit"));
    }
    CsvRecord rec;
    rec.number = record_number;

    bool line_done = false;
    while (!line_done) {
      std::string field;
      if (pos < text.size() && text[pos] == '"') {
        ++pos;
        bool closed = false;
        while (pos < text.size()) {
          if (text[pos] == '"') {
            if (pos + 1 < text.size() && text[pos + 1] == '"') {
              if (field.size() >= MAX_CSV_FIELD_BYTES) {
                return std::unexpected(
                    Error::make(ErrorCode::invalid_argument, "CSV field exceeds maximum length"));
              }
              field.push_back('"');
              pos += 2;
            } else {
              ++pos;
              closed = true;
              break;
            }
          } else {
            if (field.size() >= MAX_CSV_FIELD_BYTES) {
              return std::unexpected(
                  Error::make(ErrorCode::invalid_argument, "CSV field exceeds maximum length"));
            }
            field.push_back(text[pos++]);
          }
        }
        if (!closed) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "unterminated quoted CSV field"));
        }
        if (pos < text.size() && text[pos] != ',' && text[pos] != '\r' && text[pos] != '\n') {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "unexpected character after closing quote"));
        }
      } else {
        while (pos < text.size() && text[pos] != ',' && text[pos] != '\r' && text[pos] != '\n') {
          if (text[pos] == '"') {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "unexpected quote in unquoted CSV field"));
          }
          if (field.size() >= MAX_CSV_FIELD_BYTES) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "CSV field exceeds maximum length"));
          }
          field.push_back(text[pos++]);
        }
      }

      rec.fields.push_back(std::move(field));
      if (pos >= text.size()) {
        line_done = true;
      } else if (text[pos] == ',') {
        ++pos;
      } else if (text[pos] == '\r') {
        pos += (pos + 1 < text.size() && text[pos + 1] == '\n') ? 2 : 1;
        line_done = true;
      } else if (text[pos] == '\n') {
        ++pos;
        line_done = true;
      }
    }
    records.push_back(std::move(rec));
  }
  return records;
}

auto neutralize_csv_cell(std::string_view cell) -> std::string {
  if (cell.empty()) {
    return "";
  }
  const auto is_formula_lead = [](char ch) noexcept {
    return ch == '=' || ch == '+' || ch == '-' || ch == '@' || ch == '\t' || ch == '\r';
  };
  std::size_t idx = 0;
  while (idx < cell.size() && cell[idx] == ' ') {
    ++idx;
  }
  if (is_formula_lead(cell[0]) || (idx < cell.size() && is_formula_lead(cell[idx]))) {
    std::string out;
    out.reserve(cell.size() + 1);
    out.push_back('\'');
    out.append(cell);
    return out;
  }
  return std::string{cell};
}

auto format_csv_cell(std::string_view cell) -> std::string {
  std::string safe = neutralize_csv_cell(cell);
  const bool needs_quote = safe.find_first_of(",\"\r\n") != std::string::npos;
  if (!needs_quote) {
    return safe;
  }
  std::string out;
  out.reserve(safe.size() + 4);
  out.push_back('"');
  for (const char ch : safe) {
    if (ch == '"') {
      out.push_back('"');
    }
    out.push_back(ch);
  }
  out.push_back('"');
  return out;
}

auto format_csv_row(std::span<const std::string> cells) -> std::string {
  std::string out;
  for (std::size_t i = 0; i < cells.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.append(format_csv_cell(cells[i]));
  }
  out.append("\r\n");
  return out;
}

struct SanitizedTag {
  std::string name;
  std::string_view rest;
  bool is_closing{false};
  bool is_self_closing{false};
};

auto parse_sanitized_tag(std::string_view inside) -> SanitizedTag {
  SanitizedTag parsed;
  if (inside.front() == '/') {
    parsed.is_closing = true;
    inside.remove_prefix(1);
    inside = trim_ascii(inside);
  }
  std::size_t name_end = 0;
  while (name_end < inside.size() && !is_ascii_space(inside[name_end]) && inside[name_end] != '/') {
    ++name_end;
  }
  parsed.name = lower_ascii(inside.substr(0, name_end));
  parsed.rest = inside.substr(name_end);
  parsed.is_self_closing = !parsed.rest.empty() && trim_ascii(parsed.rest).ends_with('/');
  return parsed;
}

void apply_dropped_tag(const SanitizedTag& parsed, std::vector<std::string>& drop_stack) {
  const std::string& tag = parsed.name;
  if (parsed.is_closing) {
    if (!drop_stack.empty() && drop_stack.back() == tag) {
      drop_stack.pop_back();
    }
    return;
  }
  if (!parsed.is_self_closing && !is_void_html_element(tag)) {
    drop_stack.push_back(tag);
  }
}

void append_open_tag(std::string& out, const SanitizedTag& parsed) {
  if (parsed.name == "a") {
    const auto href = extract_href_attribute(parsed.rest);
    if (href.has_value()) {
      out.append("<a href=\"");
      out.append(escape_html_attr(*href));
      out.append("\" rel=\"noopener noreferrer\">");
    } else {
      out.append("<a>");
    }
    return;
  }
  out.push_back('<');
  out.append(parsed.name);
  if (is_void_html_element(parsed.name)) {
    out.append(" />");
  } else {
    out.push_back('>');
  }
}

void append_kept_tag(std::string& out, const SanitizedTag& parsed) {
  if (!parsed.is_closing) {
    append_open_tag(out, parsed);
    return;
  }
  if (is_void_html_element(parsed.name)) {
    return;
  }
  out.append("</");
  out.append(parsed.name);
  out.push_back('>');
}

auto find_tag_close(std::string_view html, std::size_t pos) -> std::optional<std::size_t> {
  char quote = '\0';
  for (std::size_t cursor = pos + 1; cursor < html.size(); ++cursor) {
    const char ch = html[cursor];
    if (quote != '\0') {
      if (ch == quote) {
        quote = '\0';
      }
    } else if (ch == '"' || ch == '\'') {
      quote = ch;
    } else if (ch == '>') {
      return cursor;
    }
  }
  return std::nullopt;
}

auto sanitize_html(std::string_view html) -> std::string {
  std::string out;
  out.reserve(html.size());
  std::vector<std::string> drop_stack;
  std::size_t pos = 0;

  while (pos < html.size()) {
    if (html[pos] != '<') {
      const auto next = html.find('<', pos);
      const auto chunk =
          (next == std::string_view::npos) ? html.substr(pos) : html.substr(pos, next - pos);
      if (!drop_stack.empty() && !is_ascii_space(chunk.front())) {
        out.push_back(' ');
      }
      if (drop_stack.empty()) {
        out.append(escape_html_text(chunk));
      }
      pos = (next == std::string_view::npos) ? html.size() : next;
      continue;
    }
    if (html.substr(pos).starts_with("<!--")) {
      const auto end = html.find("-->", pos + 4);
      pos = (end == std::string_view::npos) ? html.size() : end + 3;
      continue;
    }
    const auto close = find_tag_close(html, pos);
    if (!close.has_value()) {
      if (drop_stack.empty()) {
        out.append(escape_html_text(html.substr(pos)));
      }
      break;
    }
    std::string_view inside = trim_ascii(html.substr(pos + 1, *close - pos - 1));
    pos = *close + 1;
    if (inside.empty() || inside.front() == '!' || inside.front() == '?') {
      continue;
    }
    const SanitizedTag parsed = parse_sanitized_tag(inside);
    if (parsed.name.empty()) {
      continue;
    }
    if (is_dropped_html_element(parsed.name)) {
      apply_dropped_tag(parsed, drop_stack);
      continue;
    }
    if (!drop_stack.empty() || !is_allowed_html_element(parsed.name)) {
      continue;
    }
    append_kept_tag(out, parsed);
  }
  return out;
}

auto render_announcement_html(std::string_view markdown) -> std::string {
  std::string raw_html;
  raw_html.reserve(markdown.size() + 32);
  std::size_t pos = 0;
  bool in_code = false;
  bool in_list = false;

  while (pos < markdown.size()) {
    const auto nl = markdown.find('\n', pos);
    std::string_view line =
        (nl == std::string_view::npos) ? markdown.substr(pos) : markdown.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? markdown.size() : nl + 1;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    if (line.starts_with("```")) {
      if (in_list) {
        raw_html.append("</ul>");
        in_list = false;
      }
      if (!in_code) {
        raw_html.append("<pre><code>");
        in_code = true;
      } else {
        raw_html.append("</code></pre>");
        in_code = false;
      }
      continue;
    }
    if (in_code) {
      raw_html.append(escape_html_text(line));
      raw_html.push_back('\n');
      continue;
    }
    const std::string_view trimmed = trim_ascii(line);
    if (trimmed.empty()) {
      if (in_list) {
        raw_html.append("</ul>");
        in_list = false;
      }
      continue;
    }
    if (trimmed.starts_with("- ") || trimmed.starts_with("* ")) {
      if (!in_list) {
        raw_html.append("<ul>");
        in_list = true;
      }
      raw_html.append("<li>");
      raw_html.append(render_inline_markdown(trimmed.substr(2)));
      raw_html.append("</li>");
      continue;
    }
    if (in_list) {
      raw_html.append("</ul>");
      in_list = false;
    }
    std::size_t hashes = 0;
    while (hashes < trimmed.size() && hashes < 6 && trimmed[hashes] == '#') {
      ++hashes;
    }
    if (hashes > 0 && hashes < trimmed.size() && trimmed[hashes] == ' ') {
      const std::string tag = "h" + std::to_string(hashes);
      raw_html.push_back('<');
      raw_html.append(tag);
      raw_html.push_back('>');
      raw_html.append(render_inline_markdown(trim_ascii(trimmed.substr(hashes + 1))));
      raw_html.append("</");
      raw_html.append(tag);
      raw_html.push_back('>');
      continue;
    }
    raw_html.append("<p>");
    raw_html.append(render_inline_markdown(trimmed));
    raw_html.append("</p>");
  }
  if (in_list) {
    raw_html.append("</ul>");
  }
  if (in_code) {
    raw_html.append("</code></pre>");
  }
  return sanitize_html(raw_html);
}

auto parse_roster_csv(std::string_view csv_bytes) -> Result<ParsedRoster> {
  if (csv_bytes.size() > MAX_ROSTER_CSV_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "roster CSV exceeds 2 MiB limit"));
  }
  auto records = parse_csv(csv_bytes, MAX_ROSTER_ROWS + 1);
  if (!records.has_value()) {
    return std::unexpected(records.error());
  }
  if (records->empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "roster CSV is empty"));
  }
  const auto& header = (*records)[0].fields;
  if (header.empty() || lower_ascii(trim_ascii(header[0])) != "principal_id") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "roster CSV header must start with principal_id"));
  }
  const bool has_role_column = header.size() >= 2;
  if (has_role_column && lower_ascii(trim_ascii(header[1])) != "role") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "roster CSV second column must be role"));
  }
  std::optional<std::size_t> display_name_column;
  std::optional<std::size_t> is_external_column;
  for (std::size_t column = 2; column < header.size(); ++column) {
    const auto name = lower_ascii(trim_ascii(header[column]));
    if (name == "display_name" && !display_name_column.has_value()) {
      display_name_column = column;
    } else if (name == "is_external" && !is_external_column.has_value()) {
      is_external_column = column;
    } else {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "roster CSV has an unknown header column"));
    }
  }
  const std::size_t max_columns = header.size();
  if (records->size() - 1 > MAX_ROSTER_ROWS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "roster CSV exceeds 5,000 data rows"));
  }

  ParsedRoster out;
  for (std::size_t i = 1; i < records->size(); ++i) {
    const auto& rec = (*records)[i];
    ++out.processed_rows;
    const auto record_error = [&](std::string_view reason) {
      out.has_errors = true;
      if (out.row_errors.size() < MAX_ROSTER_ROW_ERRORS) {
        out.row_errors.push_back("row " + std::to_string(rec.number) + ": " + std::string{reason});
      }
    };
    if (rec.fields.empty() || rec.fields.size() > max_columns) {
      record_error("wrong column count");
      continue;
    }
    const std::string_view pid = trim_ascii(rec.fields[0]);
    if (!is_uuid_text(pid)) {
      record_error("invalid principal_id UUID");
      continue;
    }
    ClassroomRole role = ClassroomRole::learner;
    if (has_role_column && rec.fields.size() >= 2) {
      const std::string_view role_text = trim_ascii(rec.fields[1]);
      if (!role_text.empty()) {
        auto parsed_role = parse_role(role_text);
        if (!parsed_role.has_value()) {
          record_error("invalid role");
          continue;
        }
        role = *parsed_role;
      }
    }
    RosterRow row{rec.number, lower_ascii(pid), role, "", false};
    if (display_name_column.has_value() && rec.fields.size() > *display_name_column) {
      row.display_name = std::string{trim_ascii(rec.fields[*display_name_column])};
      if (row.display_name.size() > MAX_TITLE_BYTES || has_nul(row.display_name)) {
        record_error("display_name too long or malformed");
        continue;
      }
    }
    if (is_external_column.has_value() && rec.fields.size() > *is_external_column) {
      const auto flag = lower_ascii(trim_ascii(rec.fields[*is_external_column]));
      if (flag == "true" || flag == "1" || flag == "yes") {
        row.is_external = true;
      } else if (!flag.empty() && flag != "false" && flag != "0" && flag != "no") {
        record_error("is_external must be true or false");
        continue;
      }
    }
    out.rows.push_back(std::move(row));
  }
  return out;
}

auto require_classroom_manager(db::PgTransaction& tx, const authz::ActorContext& actor,
                               std::string_view classroom_id) -> Result<ClassroomScope> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "missing actor identity"));
  }
  if (!actor.effective_caps.has(authz::Capability::classroom_manage)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "classroom:manage capability required"));
  }
  auto scope = load_classroom_org(tx, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  authz::ClassroomResource resource;
  resource.classroom_id = scope->classroom_id;
  resource.organization_id = scope->organization_id;
  resource.requires_manage = true;
  if (!authz::can_access_classroom(actor, resource)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor may not manage this classroom"));
  }
  if (actor.kind != authz::ActorKind::admin) {
    auto role = load_member_role(tx, scope->classroom_id, actor.principal_id);
    if (!role.has_value()) {
      return std::unexpected(role.error());
    }
    if (!role->has_value() || (**role != ClassroomRole::owner && **role != ClassroomRole::teacher)) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "classroom owner or teacher role required"));
    }
  }
  return scope;
}

auto require_classroom_reader(db::PgTransaction& tx, const authz::ActorContext& actor,
                              std::string_view classroom_id) -> Result<ClassroomScope> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "missing actor identity"));
  }
  auto scope = load_classroom_org(tx, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  authz::ClassroomResource resource;
  resource.classroom_id = scope->classroom_id;
  resource.organization_id = scope->organization_id;
  resource.requires_manage = false;
  if (!authz::can_access_classroom(actor, resource)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor may not read this classroom"));
  }
  if (actor.kind != authz::ActorKind::admin) {
    auto role = load_member_role(tx, scope->classroom_id, actor.principal_id);
    if (!role.has_value()) {
      return std::unexpected(role.error());
    }
    if (!role->has_value()) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "classroom membership required"));
    }
  }
  return scope;
}

auto hydrate_actor_memberships(db::PgTransaction& tx, authz::ActorContext& actor) -> Result<void> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return {};
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(actor.principal_id)};
  auto res = tx.exec_params(
      "SELECT classroom_id::text, role FROM classroom_members WHERE principal_id::text = $1", params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  actor.classroom_memberships.clear();
  actor.managed_classrooms.clear();
  actor.org_memberships.clear();
  for (int row = 0; row < res->row_count(); ++row) {
    const std::string classroom_id{res->text(row, 0)};
    actor.classroom_memberships.push_back(classroom_id);
    const std::string_view role = res->text(row, 1);
    if (role == "owner" || role == "teacher") {
      actor.managed_classrooms.push_back(classroom_id);
    }
  }
  auto org_res = tx.exec_params(
      "SELECT organization_id::text FROM organization_members"
      " WHERE principal_id::text = $1 ORDER BY organization_id",
      params);
  if (!org_res.has_value()) {
    return std::unexpected(org_res.error());
  }
  for (int row = 0; row < org_res->row_count(); ++row) {
    actor.org_memberships.push_back(std::string{org_res->text(row, 0)});
  }
  return {};
}

auto claim_idempotency(db::PgTransaction& tx, const authz::ActorContext& actor,
                       std::string_view rpc_name, std::string_view idempotency_key,
                       std::string_view request_digest_input) -> Result<IdempotencyClaim> {
  IdempotencyClaim claim;
  if (idempotency_key.empty()) {
    return claim;
  }
  if (idempotency_key.size() > MAX_IDEMPOTENCY_KEY_BYTES || has_nul(idempotency_key)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid idempotency_key"));
  }
  claim.key = std::string{idempotency_key};
  claim.rpc_name = std::string{rpc_name};
  claim.caller_service = actor.service_name.empty() ? actor.principal_id : actor.service_name;
  claim.fingerprint = sha256_hex(request_digest_input);

  const std::string lock_name =
      "idem:" + claim.caller_service + ":" + claim.rpc_name + ":" + claim.key;
  auto locked = tx.acquire_advisory_xact_lock(advisory_key(lock_name));
  if (!locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::array<db::PgParam, 3> params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
  };
  auto res = tx.exec_params(
      "SELECT response_ref FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at > now()",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() > 0) {
    const auto [stored_fp, stored_id] = decode_idempotency_ref(res->text(0, 0));
    if (!stored_fp.empty() && stored_fp != claim.fingerprint) {
      return std::unexpected(
          Error::make(ErrorCode::conflict, "idempotency_key reused with different request"));
    }
    claim.is_replay = true;
    claim.resource_id = std::string{stored_id};
  }
  return claim;
}

auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                        std::string_view resource_id) -> Result<void> {
  if (claim.key.empty() || claim.is_replay) {
    return {};
  }
  const std::array<db::PgParam, 3> delete_params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
  };
  auto deleted = tx.exec_params(
      "DELETE FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at <= now()",
      delete_params);
  if (!deleted.has_value()) {
    return std::unexpected(deleted.error());
  }
  const std::string stored = claim.fingerprint + ":" + std::string{resource_id};
  const std::array<db::PgParam, 5> params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
      db::PgParam::text(stored),
      db::PgParam::int64(DEFAULT_IDEMPOTENCY_TTL_HOURS),
  };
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

auto create_organization(db::PgTransaction& tx, const authz::ActorContext& actor,
                         const NewOrganization& request) -> Result<std::string> {
  if (actor.kind != authz::ActorKind::admin || actor.principal_id.empty() ||
      !actor.effective_caps.has(authz::Capability::classroom_manage)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "admin holding classroom:manage required"));
  }
  if (!is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid actor principal_id"));
  }
  if (!is_valid_slug(request.slug)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid organization slug"));
  }
  if (!is_nonempty_trimmed(request.name) || request.name.size() > MAX_ORG_NAME_BYTES ||
      has_nul(request.name)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid organization name"));
  }
  if (request.oidc_domain.has_value() &&
      (request.oidc_domain->size() > MAX_OIDC_DOMAIN_BYTES || has_nul(*request.oidc_domain))) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid oidc_domain"));
  }
  const std::string digest_input =
      request.slug + "\n" + request.name + "\n" + request.oidc_domain.value_or("");
  auto claim = claim_idempotency(tx, actor, "CreateOrganization", request.idempotency_key,
                                 digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return claim->resource_id;
  }
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::array<db::PgParam, 4> params{
      db::PgParam::text(*id),
      db::PgParam::text(request.slug),
      db::PgParam::text(request.name),
      request.oidc_domain.has_value() ? db::PgParam::text(*request.oidc_domain) : db::PgParam::null(),
  };
  auto res = tx.exec_params(
      "INSERT INTO organizations (id, slug, name, oidc_domain)"
      " VALUES ($1::uuid, $2, $3, $4)",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::array<db::PgParam, 2> owner_params{
      db::PgParam::text(*id),
      db::PgParam::text(actor.principal_id),
  };
  auto owner = tx.exec_params(
      "INSERT INTO organization_members (organization_id, principal_id, role)"
      " VALUES ($1::uuid, $2::uuid, 'owner')",
      owner_params);
  if (!owner.has_value()) {
    return std::unexpected(owner.error());
  }
  auto finished = finish_idempotency(tx, *claim, *id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return *id;
}

auto create_classroom(db::PgTransaction& tx, const authz::ActorContext& actor,
                      const NewClassroom& request) -> Result<std::string> {
  if (actor.kind != authz::ActorKind::admin || actor.principal_id.empty() ||
      !actor.effective_caps.has(authz::Capability::classroom_manage)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "organization admin holding classroom:manage required"));
  }
  if (!is_uuid_text(request.organization_id) || !is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid UUID argument"));
  }
  if (std::find(actor.org_memberships.begin(), actor.org_memberships.end(),
                request.organization_id) == actor.org_memberships.end()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "actor is not a member of organization"));
  }
  if (!is_valid_slug(request.slug)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid classroom slug"));
  }
  if (!is_nonempty_trimmed(request.title) || request.title.size() > MAX_TITLE_BYTES ||
      has_nul(request.title)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid classroom title"));
  }
  if (request.term_label.size() > MAX_TERM_LABEL_BYTES || has_nul(request.term_label)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid term_label"));
  }
  if (request.description.size() > MAX_ANNOUNCEMENT_BODY_BYTES || has_nul(request.description)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid description"));
  }
  if (request.content_locale != "en" && request.content_locale != "th") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "content_locale must be en or th"));
  }
  const std::string digest_input = request.organization_id + "\n" + request.slug + "\n" +
                                   request.title + "\n" + request.term_label + "\n" +
                                   request.description + "\n" + request.content_locale;
  auto claim =
      claim_idempotency(tx, actor, "CreateClassroom", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return claim->resource_id;
  }
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::array<db::PgParam, 7> params{
      db::PgParam::text(*id),
      db::PgParam::text(request.organization_id),
      db::PgParam::text(request.slug),
      db::PgParam::text(request.title),
      db::PgParam::text(request.term_label),
      db::PgParam::text(request.description),
      db::PgParam::text(request.content_locale),
  };
  auto res = tx.exec_params(
      "INSERT INTO classrooms (id, organization_id, slug, title, term_label, description,"
      " content_locale) VALUES ($1::uuid, $2::uuid, $3, $4, $5, $6, $7)",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::array<db::PgParam, 2> member_params{
      db::PgParam::text(*id),
      db::PgParam::text(actor.principal_id),
  };
  auto owner = tx.exec_params(
      "INSERT INTO classroom_members (classroom_id, principal_id, role)"
      " VALUES ($1::uuid, $2::uuid, 'owner')",
      member_params);
  if (!owner.has_value()) {
    return std::unexpected(owner.error());
  }
  auto finished = finish_idempotency(tx, *claim, *id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return *id;
}

auto get_classroom(db::PgTransaction& tx, const authz::ActorContext& actor,
                   std::string_view classroom_id) -> Result<ClassroomRecord> {
  auto scope = require_classroom_reader(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  const std::array<db::PgParam, 2> params{db::PgParam::text(scope->classroom_id),
                                          db::PgParam::text(actor.principal_id)};
  auto res = tx.exec_params(
      "SELECT c.id::text, c.organization_id::text, c.slug, c.title, c.term_label,"
      "       (SELECT count(*)::bigint FROM classroom_members m WHERE m.classroom_id = c.id)::text,"
      "       c.description, c.content_locale,"
      "       (SELECT m.role FROM classroom_members m"
      "         WHERE m.classroom_id = c.id AND m.principal_id::text = $2)"
      "  FROM classrooms c"
      " WHERE c.id = $1::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "classroom not found"));
  }
  auto count = parse_db_int64(res->text(0, 5));
  if (!count.has_value()) {
    return std::unexpected(count.error());
  }
  ClassroomRecord out;
  out.classroom_id = std::string{res->text(0, 0)};
  out.organization_id = std::string{res->text(0, 1)};
  out.slug = std::string{res->text(0, 2)};
  out.title = std::string{res->text(0, 3)};
  out.term_label = std::string{res->text(0, 4)};
  out.member_count = static_cast<std::int32_t>(*count);
  out.description = std::string{res->text(0, 6)};
  out.content_locale = std::string{res->text(0, 7)};
  if (!res->is_null(0, 8)) {
    auto role = parse_role(res->text(0, 8));
    if (!role.has_value()) {
      return std::unexpected(role.error());
    }
    out.role = *role;
  }
  return out;
}

auto list_classrooms(db::PgTransaction& tx, const authz::ActorContext& actor,
                     std::string_view organization_id, const PageRequest& page)
    -> Result<ClassroomPage> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty() ||
      !actor.effective_caps.has(authz::Capability::classroom_read)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "classroom:read capability required"));
  }
  if (!organization_id.empty() && !is_uuid_text(organization_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid organization_id UUID"));
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  // Org admins see classrooms of organizations named by their trusted assertion; everyone else
  // (including service actors) sees only classrooms where a membership row exists.
  const bool is_org_admin_viewer = actor.kind == authz::ActorKind::admin;
  const std::array<db::PgParam, 6> params{
      db::PgParam::text(organization_id),
      db::PgParam::text(actor.principal_id),
      db::PgParam::text(is_org_admin_viewer ? "t" : "f"),
      db::PgParam::text(format_pg_array(actor.org_memberships)),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto res = tx.exec_params(
      "SELECT c.id::text, c.organization_id::text, c.slug, c.title, c.term_label,"
      "       (SELECT count(*)::bigint FROM classroom_members cm"
      "        WHERE cm.classroom_id = c.id)::text,"
      "       c.description, c.content_locale, m.role"
      "  FROM classrooms c"
      "  LEFT JOIN classroom_members m"
      "    ON m.classroom_id = c.id AND m.principal_id::text = $2"
      " WHERE ($1 = '' OR c.organization_id::text = $1)"
      "   AND (m.principal_id IS NOT NULL"
      "        OR ($3 = 't' AND c.organization_id::text = ANY($4::text[])))"
      " ORDER BY c.created_at ASC, c.id ASC"
      " LIMIT $5::bigint OFFSET $6::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  ClassroomPage out;
  out.classrooms.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    const int row = static_cast<int>(i);
    auto count = parse_db_int64(res->text(row, 5));
    if (!count.has_value()) {
      return std::unexpected(count.error());
    }
    ClassroomRecord record;
    record.classroom_id = std::string{res->text(row, 0)};
    record.organization_id = std::string{res->text(row, 1)};
    record.slug = std::string{res->text(row, 2)};
    record.title = std::string{res->text(row, 3)};
    record.term_label = std::string{res->text(row, 4)};
    record.member_count = static_cast<std::int32_t>(*count);
    record.description = std::string{res->text(row, 6)};
    record.content_locale = std::string{res->text(row, 7)};
    if (!res->is_null(row, 8)) {
      auto role = parse_role(res->text(row, 8));
      if (!role.has_value()) {
        return std::unexpected(role.error());
      }
      record.role = *role;
    }
    out.classrooms.push_back(std::move(record));
  }
  out.page_info = make_page_info(*window, fetched);
  return out;
}

auto upsert_member(db::PgTransaction& tx, const authz::ActorContext& actor,
                   std::string_view classroom_id, std::string_view principal_id,
                   ClassroomRole role, std::string_view display_name,
                   std::optional<bool> is_external) -> Result<MemberUpsertOutcome> {
  auto scope = require_classroom_manager(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (display_name.size() > MAX_TITLE_BYTES || has_nul(display_name)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid display_name"));
  }
  auto account_lock = tx.acquire_advisory_xact_lock(
      advisory_key("account_closed:" + std::string{principal_id}));
  if (!account_lock.has_value()) {
    return std::unexpected(account_lock.error());
  }
  auto lock = tx.acquire_advisory_xact_lock(advisory_key("classroom_roles:" + scope->classroom_id));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }
  auto existing = load_member_role(tx, scope->classroom_id, principal_id);
  if (!existing.has_value()) {
    return std::unexpected(existing.error());
  }
  const bool is_admin = actor.kind == authz::ActorKind::admin;
  std::optional<ClassroomRole> actor_role;
  if (!is_admin) {
    auto loaded_actor_role = load_member_role(tx, scope->classroom_id, actor.principal_id);
    if (!loaded_actor_role.has_value()) {
      return std::unexpected(loaded_actor_role.error());
    }
    actor_role = *loaded_actor_role;
  }
  if (!is_admin && role == ClassroomRole::owner && (!actor_role.has_value() || *actor_role != ClassroomRole::owner)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only a classroom owner may grant owner role"));
  }
  if (!is_admin && existing->has_value() &&
      (!actor_role.has_value() || *actor_role != ClassroomRole::owner) &&
      (**existing == ClassroomRole::owner || **existing == ClassroomRole::teacher)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only a classroom owner may change owner or teacher role"));
  }
  if (existing->has_value() && **existing == ClassroomRole::owner && role != ClassroomRole::owner) {
    const std::array<db::PgParam, 1> count_params{db::PgParam::text(scope->classroom_id)};
    auto owners = tx.exec_params(
        "SELECT count(*)::bigint FROM classroom_members"
        " WHERE classroom_id = $1::uuid AND role = 'owner'",
        count_params);
    if (!owners.has_value()) {
      return std::unexpected(owners.error());
    }
    auto owner_count = parse_db_int64(owners->text(0, 0));
    if (!owner_count.has_value()) {
      return std::unexpected(owner_count.error());
    }
    if (*owner_count <= 1) {
      return std::unexpected(
          Error::make(ErrorCode::conflict, "cannot demote the last classroom owner"));
    }
  }
  const bool was_member = existing->has_value();
  const std::array<db::PgParam, 5> update_params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(role_to_string(role)),
      db::PgParam::text(display_name),
      is_external.has_value() ? db::PgParam::text(*is_external ? "true" : "false")
                              : db::PgParam::null(),
  };
  const std::array<db::PgParam, 5> insert_params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(role_to_string(role)),
      db::PgParam::text(display_name),
      db::PgParam::text(is_external.value_or(false) ? "true" : "false"),
  };
  auto res = tx.exec_params(
      was_member
          ? "UPDATE classroom_members SET role = $3,"
            "  display_name = CASE WHEN $4 = '' THEN display_name ELSE $4 END,"
            "  is_external = COALESCE($5::boolean, is_external)"
            " WHERE classroom_id = $1::uuid AND principal_id = $2::uuid"
          : "INSERT INTO classroom_members (classroom_id, principal_id, role, display_name,"
            "  is_external) VALUES ($1::uuid, $2::uuid, $3, $4, $5::boolean)",
      was_member ? update_params : insert_params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  MemberUpsertOutcome out;
  out.created = !was_member;
  return out;
}

auto list_members(db::PgTransaction& tx, const authz::ActorContext& actor,
                  std::string_view classroom_id, const PageRequest& page) -> Result<MemberPage> {
  auto scope = require_classroom_reader(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  const std::array<db::PgParam, 3> params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto res = tx.exec_params(
      "SELECT principal_id::text, display_name, role, is_external::text"
      "  FROM classroom_members"
      " WHERE classroom_id = $1::uuid"
      " ORDER BY CASE role WHEN 'owner' THEN 0 WHEN 'teacher' THEN 1 ELSE 2 END,"
      "          display_name ASC, principal_id ASC"
      " LIMIT $2::bigint OFFSET $3::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  MemberPage out;
  out.members.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    const int row = static_cast<int>(i);
    auto role = parse_role(res->text(row, 2));
    if (!role.has_value()) {
      return std::unexpected(role.error());
    }
    MemberRecord member;
    member.principal_id = std::string{res->text(row, 0)};
    member.display_name = std::string{res->text(row, 1)};
    if (member.display_name.empty()) {
      member.display_name = member.principal_id;
    }
    member.role = *role;
    member.is_external = res->text(row, 3) == "true" || res->text(row, 3) == "t";
    out.members.push_back(std::move(member));
  }
  out.page_info = make_page_info(*window, fetched);
  return out;
}

auto bulk_import_roster_csv(db::PgTransaction& tx, const authz::ActorContext& actor,
                            std::string_view classroom_id, std::string_view csv_bytes,
                            bool dry_run) -> Result<RosterImportOutcome> {
  auto scope = require_classroom_manager(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto parsed = parse_roster_csv(csv_bytes);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  RosterImportOutcome outcome;
  outcome.processed_rows = parsed->processed_rows;
  outcome.row_errors = parsed->row_errors;
  if (parsed->has_errors) {
    return outcome;
  }
  const bool grant_allowed =
      actor.kind == authz::ActorKind::admin ||
      [&] {
        auto r = load_member_role(tx, scope->classroom_id, actor.principal_id);
        return r.has_value() && r->has_value() && **r == ClassroomRole::owner;
      }();

  for (const auto& row : parsed->rows) {
    if (row.role == ClassroomRole::owner && !grant_allowed) {
      outcome.row_errors.push_back("row " + std::to_string(row.record_number) +
                                   ": owner role requires classroom owner");
      continue;
    }
    if (!grant_allowed) {
      auto existing = load_member_role(tx, scope->classroom_id, row.principal_id);
      if (!existing.has_value()) {
        return std::unexpected(existing.error());
      }
      if (existing->has_value() &&
          (**existing == ClassroomRole::owner || **existing == ClassroomRole::teacher) &&
          row.role != **existing) {
        outcome.row_errors.push_back("row " + std::to_string(row.record_number) +
                                     ": only a classroom owner may change owner or teacher role");
      }
    }
  }
  if (!outcome.row_errors.empty()) {
    return outcome;
  }
  if (dry_run) {
    for (const auto& row : parsed->rows) {
      auto existing = load_member_role(tx, scope->classroom_id, row.principal_id);
      if (!existing.has_value()) {
        return std::unexpected(existing.error());
      }
      if (existing->has_value()) {
        ++outcome.updated_count;
      } else {
        ++outcome.added_count;
      }
    }
    return outcome;
  }
  for (const auto& row : parsed->rows) {
    auto res = upsert_member(tx, actor, scope->classroom_id, row.principal_id, row.role,
                             row.display_name, row.is_external ? std::optional<bool>{true}
                                                               : std::nullopt);
    if (!res.has_value()) {
      return std::unexpected(res.error());
    }
    if (res->created) {
      ++outcome.added_count;
    } else {
      ++outcome.updated_count;
    }
  }
  outcome.was_applied = true;
  return outcome;
}

auto post_announcement(db::PgTransaction& tx, const authz::ActorContext& actor,
                       const NewAnnouncement& request) -> Result<std::string> {
  auto scope = require_classroom_manager(tx, actor, request.classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid author principal_id"));
  }
  if (!is_nonempty_trimmed(request.title) || request.title.size() > MAX_TITLE_BYTES ||
      has_nul(request.title)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid announcement title"));
  }
  if (request.body_markdown.size() > MAX_ANNOUNCEMENT_BODY_BYTES ||
      has_nul(request.body_markdown) || request.body_html.size() > MAX_ANNOUNCEMENT_BODY_BYTES ||
      has_nul(request.body_html)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid announcement body"));
  }
  const std::string& body_source =
      request.body_html.empty() ? request.body_markdown : request.body_html;
  const std::string digest_input = scope->classroom_id + "\n" + request.title + "\n" +
                                   body_source + "\n" + (request.pinned ? "1" : "0");
  auto claim =
      claim_idempotency(tx, actor, "PostAnnouncement", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return claim->resource_id;
  }
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::string body_markdown = request.body_html.empty() ? request.body_markdown : "";
  const std::string body_html = request.body_html.empty()
                                    ? render_announcement_html(request.body_markdown)
                                    : sanitize_html(request.body_html);
  const std::array<db::PgParam, 6> params{
      db::PgParam::text(*id),
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(actor.principal_id),
      db::PgParam::text(request.title),
      db::PgParam::text(body_markdown),
      db::PgParam::text(body_html),
  };
  const std::string_view sql =
      request.pinned
          ? "INSERT INTO announcements (id, classroom_id, author_principal_id, title, body_markdown, body_html, pinned)"
            " VALUES ($1::uuid, $2::uuid, $3::uuid, $4, $5, $6, true)"
          : "INSERT INTO announcements (id, classroom_id, author_principal_id, title, body_markdown, body_html, pinned)"
            " VALUES ($1::uuid, $2::uuid, $3::uuid, $4, $5, $6, false)";
  auto res = tx.exec_params(sql, params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  auto finished = finish_idempotency(tx, *claim, *id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return *id;
}

auto list_announcements(db::PgTransaction& tx, const authz::ActorContext& actor,
                        std::string_view classroom_id, const PageRequest& page)
    -> Result<AnnouncementPage> {
  auto scope = require_classroom_reader(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  const std::array<db::PgParam, 3> params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto res = tx.exec_params(
      "SELECT a.id::text, a.author_principal_id::text, a.title, a.body_html, a.pinned::text,"
      "       trunc(extract(epoch from a.posted_at) * 1000000)::bigint::text,"
      "       COALESCE(NULLIF(m.display_name, ''), a.author_principal_id::text)"
      "  FROM announcements a"
      "  LEFT JOIN classroom_members m"
      "    ON m.classroom_id = a.classroom_id AND m.principal_id = a.author_principal_id"
      " WHERE a.classroom_id = $1::uuid"
      " ORDER BY a.pinned DESC, a.posted_at DESC, a.id DESC"
      " LIMIT $2::bigint OFFSET $3::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  AnnouncementPage out;
  out.announcements.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    const int row = static_cast<int>(i);
    auto posted_us = parse_db_int64(res->text(row, 5));
    if (!posted_us.has_value()) {
      return std::unexpected(posted_us.error());
    }
    AnnouncementRecord item;
    item.announcement_id = std::string{res->text(row, 0)};
    item.author_principal_id = std::string{res->text(row, 1)};
    item.title = std::string{res->text(row, 2)};
    item.body_html = std::string{res->text(row, 3)};
    item.pinned = res->text(row, 4) == "true" || res->text(row, 4) == "t";
    item.posted_at_us = *posted_us;
    item.author_display_name = std::string{res->text(row, 6)};
    out.announcements.push_back(std::move(item));
  }
  out.page_info = make_page_info(*window, fetched);
  return out;
}

auto create_assignment(db::PgTransaction& tx, const authz::ActorContext& actor,
                       const NewAssignment& request) -> Result<std::string> {
  auto scope = require_classroom_manager(tx, actor, request.classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!is_nonempty_trimmed(request.title) || request.title.size() > MAX_TITLE_BYTES ||
      has_nul(request.title)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid assignment title"));
  }
  if (!is_nonempty_trimmed(request.task_id) || request.task_id.size() > MAX_TASK_ID_BYTES ||
      has_nul(request.task_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid task_id"));
  }
  if (request.task_version <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_version must be positive"));
  }
  if (!std::isfinite(request.late_penalty_percent_per_day) ||
      request.late_penalty_percent_per_day < 0.0 || request.late_penalty_percent_per_day > 100.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "late_penalty_percent_per_day must be in [0, 100]"));
  }
  if (request.open_at_us.has_value() && request.due_at_us.has_value() &&
      *request.due_at_us < *request.open_at_us) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "due_at must be on or after open_at"));
  }
  if (request.olympiad_window_seconds.has_value() &&
      (*request.olympiad_window_seconds < MIN_OLYMPIAD_WINDOW_SECONDS ||
       *request.olympiad_window_seconds > MAX_OLYMPIAD_WINDOW_SECONDS)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "olympiad_window_seconds must be in [300, 86400]"));
  }
  const std::string digest_input =
      scope->classroom_id + "\n" + request.title + "\n" + request.task_id + "\n" +
      std::to_string(request.task_version) + "\n" +
      std::string{scoring_mode_to_string(request.scoring_mode)} + "\n" +
      std::string{late_policy_to_string(request.late_policy)} + "\n" +
      format_double(request.late_penalty_percent_per_day) + "\n" +
      (request.open_at_us.has_value() ? std::to_string(*request.open_at_us) : "") + "\n" +
      (request.due_at_us.has_value() ? std::to_string(*request.due_at_us) : "") + "\n" +
      (request.olympiad_window_seconds.has_value()
           ? std::to_string(*request.olympiad_window_seconds)
           : "");
  auto claim =
      claim_idempotency(tx, actor, "CreateAssignment", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return claim->resource_id;
  }
  auto assignment_lock = tx.acquire_advisory_xact_lock(advisory_key("assignments:" + scope->classroom_id));
  if (!assignment_lock.has_value()) {
    return std::unexpected(assignment_lock.error());
  }
  const std::array<db::PgParam, 1> count_params{db::PgParam::text(scope->classroom_id)};
  auto count_res = tx.exec_params(
      "SELECT count(*)::bigint FROM assignments WHERE classroom_id = $1::uuid", count_params);
  if (!count_res.has_value()) {
    return std::unexpected(count_res.error());
  }
  auto assignment_count = parse_db_int64(count_res->text(0, 0));
  if (!assignment_count.has_value()) {
    return std::unexpected(assignment_count.error());
  }
  if (*assignment_count >= static_cast<std::int64_t>(MAX_ASSIGNMENTS_PER_CLASSROOM)) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "classroom assignment limit reached"));
  }
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::array<db::PgParam, 11> params{
      db::PgParam::text(*id),
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(request.title),
      db::PgParam::text(request.task_id),
      db::PgParam::int32(request.task_version),
      db::PgParam::text(scoring_mode_to_string(request.scoring_mode)),
      request.open_at_us.has_value() ? db::PgParam::int64(*request.open_at_us) : db::PgParam::null(),
      request.due_at_us.has_value() ? db::PgParam::int64(*request.due_at_us) : db::PgParam::null(),
      db::PgParam::text(late_policy_to_string(request.late_policy)),
      db::PgParam::text(format_double(request.late_penalty_percent_per_day)),
      request.olympiad_window_seconds.has_value() ? db::PgParam::int32(*request.olympiad_window_seconds)
                                                  : db::PgParam::null(),
  };
  auto res = tx.exec_params(
      "INSERT INTO assignments ("
      "  id, classroom_id, title, task_id, task_version, scoring_mode,"
      "  open_at, due_at, late_policy, late_penalty_percent_per_day, olympiad_window_seconds"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3, $4, $5::int, $6,"
      "  CASE WHEN $7::bigint IS NULL THEN NULL ELSE '1970-01-01T00:00:00Z'::timestamptz + ($7::bigint * interval '1 microsecond') END,"
      "  CASE WHEN $8::bigint IS NULL THEN NULL ELSE '1970-01-01T00:00:00Z'::timestamptz + ($8::bigint * interval '1 microsecond') END,"
      "  $9, $10::double precision, $11::int"
      ")",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  auto finished = finish_idempotency(tx, *claim, *id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return *id;
}

auto list_assignments(db::PgTransaction& tx, const authz::ActorContext& actor,
                      std::string_view classroom_id, const PageRequest& page)
    -> Result<AssignmentPage> {
  auto scope = require_classroom_reader(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  const std::array<db::PgParam, 3> params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto res = tx.exec_params(
      "SELECT id::text, classroom_id::text, title, task_id, task_version::text, scoring_mode,"
      "       CASE WHEN open_at IS NULL THEN NULL ELSE trunc(extract(epoch from open_at) * 1000000)::bigint::text END,"
      "       CASE WHEN due_at IS NULL THEN NULL ELSE trunc(extract(epoch from due_at) * 1000000)::bigint::text END,"
      "       late_policy, late_penalty_percent_per_day::text, olympiad_window_seconds::text,"
      "       max_score::text, trunc(extract(epoch from created_at) * 1000000)::bigint::text"
      "  FROM assignments"
      " WHERE classroom_id = $1::uuid"
      " ORDER BY created_at ASC, id ASC"
      " LIMIT $2::bigint OFFSET $3::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  AssignmentPage out;
  out.assignments.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    auto item = decode_assignment_row(*res, static_cast<int>(i));
    if (!item.has_value()) {
      return std::unexpected(item.error());
    }
    out.assignments.push_back(std::move(*item));
  }
  out.page_info = make_page_info(*window, fetched);
  return out;
}

auto list_assignments_for_learner(db::PgTransaction& tx, const authz::ActorContext& actor,
                                  std::string_view classroom_id, const PageRequest& page,
                                  std::string_view principal_id) -> Result<AssignmentPage> {
  if (!principal_id.empty() && !is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (!principal_id.empty() && actor.principal_id != principal_id &&
      !actor.effective_caps.has(authz::Capability::classroom_manage)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "classroom:manage is required to read another principal's scores"));
  }
  auto page_result = list_assignments(tx, actor, classroom_id, page);
  if (!page_result.has_value()) {
    return page_result;
  }
  auto now_res = tx.exec_params(
      "SELECT trunc(extract(epoch from now()) * 1000000)::bigint::text",
      std::span<const db::PgParam>{});
  if (!now_res.has_value()) {
    return std::unexpected(now_res.error());
  }
  auto now_us = parse_db_int64(now_res->text(0, 0));
  if (!now_us.has_value()) {
    return std::unexpected(now_us.error());
  }
  for (auto& assignment : page_result->assignments) {
    if (assignment.open_at_us.has_value() && *now_us < *assignment.open_at_us) {
      assignment.status = "scheduled";
    } else if (assignment.due_at_us.has_value() && *now_us > *assignment.due_at_us) {
      assignment.status = "closed";
    } else {
      assignment.status = "open";
    }
  }
  if (principal_id.empty() || page_result->assignments.empty()) {
    return page_result;
  }
  std::vector<std::string> assignment_ids;
  assignment_ids.reserve(page_result->assignments.size());
  for (const auto& assignment : page_result->assignments) {
    assignment_ids.push_back(assignment.assignment_id);
  }
  const std::array<db::PgParam, 2> entry_params{
      db::PgParam::text(principal_id),
      db::PgParam::text(format_pg_array(assignment_ids)),
  };
  auto entries = tx.exec_params(
      "SELECT assignment_id::text, final_score::text FROM gradebook_entries"
      " WHERE principal_id = $1::uuid AND assignment_id = ANY($2::uuid[])",
      entry_params);
  if (!entries.has_value()) {
    return std::unexpected(entries.error());
  }
  for (int row = 0; row < entries->row_count(); ++row) {
    const std::string assignment_id{entries->text(row, 0)};
    auto score = parse_db_double(entries->text(row, 1));
    if (!score.has_value()) {
      return std::unexpected(score.error());
    }
    for (auto& assignment : page_result->assignments) {
      if (assignment.assignment_id == assignment_id) {
        assignment.is_submitted = true;
        assignment.score = *score;
        break;
      }
    }
  }
  return page_result;
}

auto load_assignment(db::PgTransaction& tx, std::string_view assignment_id)
    -> Result<AssignmentRecord> {
  if (!is_uuid_text(assignment_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid assignment_id UUID"));
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(assignment_id)};
  auto res = tx.exec_params(
      "SELECT id::text, classroom_id::text, title, task_id, task_version::text, scoring_mode,"
      "       CASE WHEN open_at IS NULL THEN NULL ELSE trunc(extract(epoch from open_at) * 1000000)::bigint::text END,"
      "       CASE WHEN due_at IS NULL THEN NULL ELSE trunc(extract(epoch from due_at) * 1000000)::bigint::text END,"
      "       late_policy, late_penalty_percent_per_day::text, olympiad_window_seconds::text,"
      "       max_score::text, trunc(extract(epoch from created_at) * 1000000)::bigint::text"
      "  FROM assignments"
      " WHERE id = $1::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "assignment not found"));
  }
  return decode_assignment_row(*res, 0);
}

auto set_student_accommodation(db::PgTransaction& tx, const authz::ActorContext& actor,
                               const SetAccommodation& request) -> Result<std::string> {
  auto assignment = load_assignment(tx, request.assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  auto scope = require_classroom_manager(tx, actor, assignment->classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!is_uuid_text(request.principal_id) || !is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto account_lock = tx.acquire_advisory_xact_lock(
      advisory_key("account_closed:" + std::string{request.principal_id}));
  if (!account_lock.has_value()) {
    return std::unexpected(account_lock.error());
  }
  auto grade_lock = tx.acquire_advisory_xact_lock(
      advisory_key("grade:" + assignment->assignment_id + ":" + request.principal_id));
  if (!grade_lock.has_value()) {
    return std::unexpected(grade_lock.error());
  }
  if (request.extra_time_seconds < 0 || request.extra_time_seconds > MAX_EXTRA_TIME_SECONDS) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid extra_time_seconds"));
  }
  if (!is_nonempty_trimmed(request.reason) ||
      request.reason.size() > MAX_ACCOMMODATION_REASON_BYTES || has_nul(request.reason)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid accommodation reason"));
  }
  const std::string digest_input = assignment->assignment_id + "\n" + request.principal_id + "\n" +
                                   std::to_string(request.extra_time_seconds) + "\n" +
                                   (request.extended_due_at_us.has_value()
                                        ? std::to_string(*request.extended_due_at_us)
                                        : "") +
                                   "\n" + sha256_hex(request.reason);
  auto claim =
      claim_idempotency(tx, actor, "SetStudentAccommodation", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    return claim->resource_id;
  }
  auto id = new_uuid();
  if (!id.has_value()) {
    return std::unexpected(id.error());
  }
  const std::array<db::PgParam, 7> params{
      db::PgParam::text(*id),
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(request.principal_id),
      db::PgParam::int64(request.extra_time_seconds),
      request.extended_due_at_us.has_value() ? db::PgParam::int64(*request.extended_due_at_us)
                                             : db::PgParam::null(),
      db::PgParam::text(request.reason),
      db::PgParam::text(actor.principal_id),
  };
  auto res = tx.exec_params(
      "INSERT INTO student_accommodations ("
      "  id, assignment_id, principal_id, extra_time_seconds, extended_due_at, reason, granted_by_principal_id"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3::uuid, $4::int,"
      "  CASE WHEN $5::bigint IS NULL THEN NULL ELSE '1970-01-01T00:00:00Z'::timestamptz + ($5::bigint * interval '1 microsecond') END,"
      "  $6, $7::uuid"
      ") ON CONFLICT (assignment_id, principal_id) DO UPDATE SET"
      "  extra_time_seconds = EXCLUDED.extra_time_seconds,"
      "  extended_due_at = EXCLUDED.extended_due_at,"
      "  reason = EXCLUDED.reason,"
      "  granted_by_principal_id = EXCLUDED.granted_by_principal_id,"
      "  updated_at = now()"
      " RETURNING id::text",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  std::string stored_id{res->text(0, 0)};
  if (assignment->olympiad_window_seconds.has_value()) {
    const std::int64_t total_seconds =
        static_cast<std::int64_t>(*assignment->olympiad_window_seconds) + request.extra_time_seconds;
    const std::array<db::PgParam, 3> timer_params{
        db::PgParam::text(assignment->assignment_id),
        db::PgParam::text(request.principal_id),
        db::PgParam::int64(total_seconds),
    };
    auto timer_update = tx.exec_params(
        "UPDATE olympiad_timer_sessions"
        "   SET ends_at = started_at + make_interval(secs => $3::bigint)"
        " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid"
        "   AND ends_at > now()",
        timer_params);
    if (!timer_update.has_value()) {
      return std::unexpected(timer_update.error());
    }
  }
  auto finished = finish_idempotency(tx, *claim, stored_id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return stored_id;
}

auto get_student_accommodation(db::PgTransaction& tx, const authz::ActorContext& actor,
                               std::string_view assignment_id, std::string_view principal_id)
    -> Result<std::optional<AccommodationRecord>> {
  auto assignment = load_assignment(tx, assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  auto scope = require_classroom_manager(tx, actor, assignment->classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(principal_id),
  };
  auto res = tx.exec_params(
      "SELECT id::text, assignment_id::text, principal_id::text, extra_time_seconds::text,"
      "       CASE WHEN extended_due_at IS NULL THEN NULL ELSE trunc(extract(epoch from extended_due_at) * 1000000)::bigint::text END,"
      "       reason, granted_by_principal_id::text"
      "  FROM student_accommodations"
      " WHERE assignment_id = $1::uuid AND principal_id = $2::uuid",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::optional<AccommodationRecord>{std::nullopt};
  }
  auto extra = parse_db_int64(res->text(0, 3));
  if (!extra.has_value()) {
    return std::unexpected(extra.error());
  }
  auto extended = read_optional_int64(*res, 0, 4);
  if (!extended.has_value()) {
    return std::unexpected(extended.error());
  }
  AccommodationRecord rec;
  rec.accommodation_id = std::string{res->text(0, 0)};
  rec.assignment_id = std::string{res->text(0, 1)};
  rec.principal_id = std::string{res->text(0, 2)};
  rec.extra_time_seconds = *extra;
  rec.extended_due_at_us = *extended;
  rec.reason = std::string{res->text(0, 5)};
  rec.granted_by_principal_id = std::string{res->text(0, 6)};
  return std::optional<AccommodationRecord>{std::move(rec)};
}

auto handle_account_closed(db::PgTransaction& tx, const authz::ActorContext& actor,
                           std::string_view principal_id) -> Result<AccountErasureReport> {
  if (actor.kind != authz::ActorKind::service && actor.kind != authz::ActorKind::admin) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "service or admin actor required"));
  }
  if (actor.principal_id.empty() ||
      !actor.effective_caps.has(authz::Capability::user_write)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "user:write capability required"));
  }
  if (!is_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  AccountErasureReport report;
  auto lock = tx.acquire_advisory_xact_lock(advisory_key("account_closed:" + std::string{principal_id}));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }

  auto acc = tx.exec_params("DELETE FROM student_accommodations WHERE principal_id = $1::uuid", params);
  if (!acc.has_value()) {
    return std::unexpected(acc.error());
  }
  report.accommodations_deleted = acc->affected_rows();

  auto org_mem = tx.exec_params(
      "DELETE FROM organization_members WHERE principal_id = $1::uuid", params);
  if (!org_mem.has_value()) {
    return std::unexpected(org_mem.error());
  }
  report.organization_memberships_deleted = org_mem->affected_rows();

  auto mem = tx.exec_params("DELETE FROM classroom_members WHERE principal_id = $1::uuid", params);
  if (!mem.has_value()) {
    return std::unexpected(mem.error());
  }
  report.memberships_deleted = mem->affected_rows();

  auto timers = tx.exec_params("DELETE FROM olympiad_timer_sessions WHERE principal_id = $1::uuid", params);
  if (!timers.has_value()) {
    return std::unexpected(timers.error());
  }
  report.timer_sessions_deleted = timers->affected_rows();

  auto grades = tx.exec_params("DELETE FROM gradebook_entries WHERE principal_id = $1::uuid", params);
  if (!grades.has_value()) {
    return std::unexpected(grades.error());
  }
  report.gradebook_entries_deleted = grades->affected_rows();

  auto pairs = tx.exec_params(
      "DELETE FROM similarity_pairs"
      " WHERE left_principal_id = $1::uuid OR right_principal_id = $1::uuid",
      params);
  if (!pairs.has_value()) {
    return std::unexpected(pairs.error());
  }
  report.similarity_pairs_deleted = pairs->affected_rows();

  auto clusters = tx.exec_params(
      "DELETE FROM similarity_clusters WHERE $1::uuid = ANY(principal_ids)", params);
  if (!clusters.has_value()) {
    return std::unexpected(clusters.error());
  }
  report.similarity_clusters_deleted = clusters->affected_rows();

  auto reviewed = tx.exec_params(
      "UPDATE similarity_pairs"
      "   SET review_note = '', reviewed_by_principal_id = NULL, reviewed_at = NULL,"
      "       review_status = 'unreviewed'"
      " WHERE reviewed_by_principal_id = $1::uuid",
      params);
  if (!reviewed.has_value()) {
    return std::unexpected(reviewed.error());
  }
  return report;
}

}  // namespace cms::classroom
