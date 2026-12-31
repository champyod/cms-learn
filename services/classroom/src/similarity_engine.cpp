#include <cms/classroom/similarity_engine.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <tree_sitter/api.h>
#include <tree_sitter/tree-sitter-c.h>

#include <cms/db/outbox_store.hpp>

namespace cms::classroom {
namespace {

constexpr std::string_view SIMILARITY_COMPLETED_SUBJECT =
    "cms.domain.classroom.similarity_completed";
constexpr std::string_view SIMILARITY_COMPLETED_PROTO_TYPE = "cms.v1.SimilarityRunCompletedEvent";
constexpr std::size_t MAX_REVIEW_NOTE_BYTES = 2000;
constexpr std::uint64_t ROLLING_BASE = 1315423911ULL;
constexpr std::int32_t HIGHLIGHT_MERGE_GAP = 2;

class TsParserGuard {
 public:
  TsParserGuard() noexcept : parser_(ts_parser_new()) {}
  ~TsParserGuard() noexcept {
    if (parser_ != nullptr) {
      ts_parser_delete(parser_);
    }
  }
  TsParserGuard(const TsParserGuard&) = delete;
  auto operator=(const TsParserGuard&) -> TsParserGuard& = delete;
  TsParserGuard(TsParserGuard&& other) noexcept : parser_(std::exchange(other.parser_, nullptr)) {}
  auto operator=(TsParserGuard&& other) noexcept -> TsParserGuard& {
    if (this != &other) {
      if (parser_ != nullptr) {
        ts_parser_delete(parser_);
      }
      parser_ = std::exchange(other.parser_, nullptr);
    }
    return *this;
  }
  [[nodiscard]] auto get() const noexcept -> TSParser* { return parser_; }

 private:
  TSParser* parser_{nullptr};
};

class TsTreeGuard {
 public:
  explicit TsTreeGuard(TSTree* tree) noexcept : tree_(tree) {}
  ~TsTreeGuard() noexcept {
    if (tree_ != nullptr) {
      ts_tree_delete(tree_);
    }
  }
  TsTreeGuard(const TsTreeGuard&) = delete;
  auto operator=(const TsTreeGuard&) -> TsTreeGuard& = delete;
  TsTreeGuard(TsTreeGuard&& other) noexcept : tree_(std::exchange(other.tree_, nullptr)) {}
  auto operator=(TsTreeGuard&& other) noexcept -> TsTreeGuard& {
    if (this != &other) {
      if (tree_ != nullptr) {
        ts_tree_delete(tree_);
      }
      tree_ = std::exchange(other.tree_, nullptr);
    }
    return *this;
  }
  [[nodiscard]] auto get() const noexcept -> TSTree* { return tree_; }

 private:
  TSTree* tree_{nullptr};
};

class TsCursorGuard {
 public:
  explicit TsCursorGuard(TSNode root) noexcept : cursor_(ts_tree_cursor_new(root)) {}
  ~TsCursorGuard() noexcept { ts_tree_cursor_delete(&cursor_); }
  TsCursorGuard(const TsCursorGuard&) = delete;
  auto operator=(const TsCursorGuard&) -> TsCursorGuard& = delete;
  TsCursorGuard(TsCursorGuard&&) = delete;
  auto operator=(TsCursorGuard&&) -> TsCursorGuard& = delete;
  [[nodiscard]] auto get() noexcept -> TSTreeCursor* { return &cursor_; }

 private:
  TSTreeCursor cursor_{};
};

struct ParseDeadline {
  std::chrono::steady_clock::time_point deadline;
  bool timed_out{false};
};

auto check_parse_deadline(TSParseState* state) -> bool {
  if (state == nullptr || state->payload == nullptr) {
    return false;
  }
  auto* ctx = static_cast<ParseDeadline*>(state->payload);
  if (std::chrono::steady_clock::now() >= ctx->deadline) {
    ctx->timed_out = true;
    return true;
  }
  return false;
}

auto lower_ascii_copy(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    if (ch >= 'A' && ch <= 'Z') {
      out.push_back(static_cast<char>(ch - 'A' + 'a'));
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

auto fnv1a_64(std::string_view text) noexcept -> std::uint64_t {
  constexpr std::uint64_t OFFSET = 14695981039346656037ULL;
  constexpr std::uint64_t PRIME = 1099511628211ULL;
  std::uint64_t hash = OFFSET;
  for (const char ch : text) {
    hash ^= static_cast<unsigned char>(ch);
    hash *= PRIME;
  }
  return hash;
}

auto is_ts_identifier_type(std::string_view type) noexcept -> bool {
  return type == "identifier" || type == "field_identifier" || type == "type_identifier" ||
         type == "namespace_identifier" || type == "statement_identifier" ||
         type == "primitive_type";
}

auto is_ts_string_type(std::string_view type) noexcept -> bool {
  return type == "string_literal" || type == "char_literal" || type == "raw_string_literal" ||
         type == "system_lib_string" || type == "string" || type == "character" ||
         type == "string_content";
}

auto is_ts_number_type(std::string_view type) noexcept -> bool {
  return type == "number_literal" || type == "integer_literal" || type == "float_literal" ||
         type == "integer" || type == "float";
}

auto is_ts_comment_type(std::string_view type) noexcept -> bool {
  return type == "comment" || type == "line_comment" || type == "block_comment";
}

auto normalize_with_tree_sitter(std::string_view source, const TSLanguage* language)
    -> Result<std::vector<Token>> {
  if (language == nullptr) {
    return std::unexpected(Error::make(ErrorCode::internal, "null Tree-sitter language grammar"));
  }
  if (source.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "source too large to parse"));
  }
  TsParserGuard parser;
  if (parser.get() == nullptr) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to allocate Tree-sitter parser"));
  }
  if (!ts_parser_set_language(parser.get(), language)) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to set Tree-sitter grammar"));
  }

  struct SliceInput {
    std::string_view text;
  };
  SliceInput input_ctx{source};
  TSInput input{};
  input.payload = &input_ctx;
  input.read = [](void* payload, std::uint32_t byte_index, TSPoint, std::uint32_t* bytes_read)
      -> const char* {
    const auto* ctx = static_cast<const SliceInput*>(payload);
    if (byte_index >= ctx->text.size()) {
      *bytes_read = 0;
      return nullptr;
    }
    *bytes_read = static_cast<std::uint32_t>(ctx->text.size() - byte_index);
    return ctx->text.data() + byte_index;
  };
  input.encoding = TSInputEncodingUTF8;
  input.decode = nullptr;

  ParseDeadline deadline_ctx{
      std::chrono::steady_clock::now() + std::chrono::microseconds(PARSE_TIMEOUT_MICROS),
      false,
  };
  TSParseOptions options{};
  options.payload = &deadline_ctx;
  options.progress_callback = check_parse_deadline;

  TsTreeGuard tree(ts_parser_parse_with_options(parser.get(), nullptr, input, options));
  if (deadline_ctx.timed_out) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "source parse timed out"));
  }
  if (tree.get() == nullptr) {
    return std::unexpected(Error::make(ErrorCode::internal, "Tree-sitter parse returned null"));
  }

  const TSNode root = ts_tree_root_node(tree.get());
  if (ts_node_is_null(root)) {
    return std::vector<Token>{};
  }

  std::vector<Token> tokens;
  TsCursorGuard cursor(root);
  bool reached_end = false;
  while (!reached_end) {
    const TSNode node = ts_tree_cursor_current_node(cursor.get());
    const std::string_view type = ts_node_type(node);
    const std::int32_t line = static_cast<std::int32_t>(ts_node_start_point(node).row) + 1;
    const bool skip_subtree = ts_node_is_extra(node) || ts_node_is_missing(node) ||
                              is_ts_comment_type(type);

    bool descend = false;
    if (!skip_subtree) {
      if (is_ts_string_type(type)) {
        tokens.push_back(Token{"STR", line});
      } else if (is_ts_number_type(type)) {
        tokens.push_back(Token{"NUM", line});
      } else if (is_ts_identifier_type(type)) {
        tokens.push_back(Token{"ID", line});
      } else if (ts_node_child_count(node) == 0) {
        if (!type.empty()) {
          tokens.push_back(Token{std::string{type}, line});
        }
      } else {
        if (ts_node_is_named(node)) {
          tokens.push_back(Token{std::string{type}, line});
        }
        descend = true;
      }
    }

    if (descend && ts_tree_cursor_goto_first_child(cursor.get())) {
      continue;
    }
    while (!ts_tree_cursor_goto_next_sibling(cursor.get())) {
      if (!ts_tree_cursor_goto_parent(cursor.get())) {
        reached_end = true;
        break;
      }
    }
  }
  return tokens;
}

auto is_keyword(SourceLanguage language, std::string_view word) noexcept -> bool {
  static constexpr std::array<std::string_view, 32> PY_KW{
      "False", "None",   "True",   "and",    "as",       "assert", "async",  "await",
      "break", "class",  "continue", "def",  "del",      "elif",   "else",   "except",
      "finally", "for",  "from",   "global", "if",       "import", "in",     "is",
      "lambda", "nonlocal", "not", "or",     "pass",     "raise",  "return", "try",
  };
  static constexpr std::array<std::string_view, 4> PY_KW_EXTRA{"while", "with", "yield", "match"};
  static constexpr std::array<std::string_view, 34> JAVA_KW{
      "abstract", "boolean", "break",    "byte",      "case",      "catch",    "char",
      "class",    "const",   "continue", "default",   "do",        "double",   "else",
      "enum",     "extends", "false",    "final",     "finally",   "float",    "for",
      "if",       "implements", "import", "instanceof", "int",     "interface", "long",
      "new",      "null",    "package",  "private",   "protected", "public",
  };
  static constexpr std::array<std::string_view, 12> JAVA_KW_EXTRA{
      "return", "short", "static", "super", "switch", "this",
      "throw",  "throws", "true",  "try",   "void",   "while",
  };
  static constexpr std::array<std::string_view, 32> RUST_KW{
      "as",     "async",  "await",  "break",  "const",  "continue", "crate",  "else",
      "enum",   "extern", "false",  "fn",     "for",    "if",       "impl",   "in",
      "let",    "loop",   "match",  "mod",    "move",   "mut",      "pub",    "ref",
      "return", "self",   "Self",   "static", "struct", "super",    "trait",  "true",
  };
  static constexpr std::array<std::string_view, 6> RUST_KW_EXTRA{
      "type", "unsafe", "use", "where", "while", "macro_rules",
  };
  const auto in_list = [word](std::span<const std::string_view> list) noexcept {
    return std::find(list.begin(), list.end(), word) != list.end();
  };
  switch (language) {
    case SourceLanguage::python:
      return in_list(PY_KW) || in_list(PY_KW_EXTRA);
    case SourceLanguage::java:
      return in_list(JAVA_KW) || in_list(JAVA_KW_EXTRA);
    case SourceLanguage::rust:
      return in_list(RUST_KW) || in_list(RUST_KW_EXTRA);
    case SourceLanguage::c:
    case SourceLanguage::cpp:
      return false;
  }
  return false;
}

auto is_ident_start(char ch) noexcept -> bool {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

auto is_ident_char(char ch) noexcept -> bool {
  return is_ident_start(ch) || (ch >= '0' && ch <= '9');
}

auto is_digit(char ch) noexcept -> bool { return ch >= '0' && ch <= '9'; }

auto structural_tokenize(SourceLanguage language, std::string_view source) -> std::vector<Token> {
  std::vector<Token> tokens;
  std::size_t pos = 0;
  std::int32_t line = 1;
  const bool hash_comment = language == SourceLanguage::python;
  const bool slash_comment = language != SourceLanguage::python;

  while (pos < source.size()) {
    const char ch = source[pos];
    if (ch == '\n') {
      ++line;
      ++pos;
      continue;
    }
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\f' || ch == '\v') {
      ++pos;
      continue;
    }
    if (hash_comment && ch == '#') {
      while (pos < source.size() && source[pos] != '\n') {
        ++pos;
      }
      continue;
    }
    if (slash_comment && ch == '/' && pos + 1 < source.size() && source[pos + 1] == '/') {
      pos += 2;
      while (pos < source.size() && source[pos] != '\n') {
        ++pos;
      }
      continue;
    }
    if (slash_comment && ch == '/' && pos + 1 < source.size() && source[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < source.size() && !(source[pos] == '*' && source[pos + 1] == '/')) {
        if (source[pos] == '\n') {
          ++line;
        }
        ++pos;
      }
      pos = std::min(source.size(), pos + 2);
      continue;
    }
    if (ch == '"' || ch == '\'') {
      const std::int32_t start_line = line;
      const char quote = ch;
      const bool triple = hash_comment && pos + 2 < source.size() && source[pos + 1] == quote &&
                          source[pos + 2] == quote;
      if (triple) {
        pos += 3;
        while (pos + 2 < source.size() &&
               !(source[pos] == quote && source[pos + 1] == quote && source[pos + 2] == quote)) {
          if (source[pos] == '\n') {
            ++line;
          }
          if (source[pos] == '\\' && pos + 1 < source.size()) {
            ++pos;
          }
          ++pos;
        }
        pos = std::min(source.size(), pos + 3);
      } else {
        ++pos;
        while (pos < source.size() && source[pos] != quote) {
          if (source[pos] == '\n') {
            ++line;
          }
          if (source[pos] == '\\' && pos + 1 < source.size()) {
            ++pos;
          }
          ++pos;
        }
        if (pos < source.size()) {
          ++pos;
        }
      }
      tokens.push_back(Token{"STR", start_line});
      continue;
    }
    if (is_digit(ch)) {
      const std::int32_t start_line = line;
      while (pos < source.size() &&
             (is_ident_char(source[pos]) || source[pos] == '.')) {
        ++pos;
      }
      tokens.push_back(Token{"NUM", start_line});
      continue;
    }
    if (is_ident_start(ch)) {
      const std::int32_t start_line = line;
      const std::size_t start = pos;
      while (pos < source.size() && is_ident_char(source[pos])) {
        ++pos;
      }
      const std::string_view word = source.substr(start, pos - start);
      if (is_keyword(language, word)) {
        tokens.push_back(Token{std::string{word}, start_line});
      } else {
        tokens.push_back(Token{"ID", start_line});
      }
      continue;
    }
    if (pos + 1 < source.size()) {
      const std::string_view two = source.substr(pos, 2);
      if (two == "==" || two == "!=" || two == "<=" || two == ">=" || two == "&&" ||
          two == "||" || two == "->" || two == "=>" || two == "::" || two == "+=" ||
          two == "-=" || two == "*=" || two == "/=" || two == "<<" || two == ">>" ||
          two == ".." || two == "**" || two == "//") {
        tokens.push_back(Token{std::string{two}, line});
        pos += 2;
        continue;
      }
    }
    tokens.push_back(Token{std::string{ch}, line});
    ++pos;
  }
  return tokens;
}

class UnionFind {
 public:
  explicit UnionFind(std::size_t count) : parent_(count), rank_(count, 0) {
    std::iota(parent_.begin(), parent_.end(), 0U);
  }
  auto find(std::size_t node) -> std::size_t {
    while (parent_[node] != node) {
      parent_[node] = parent_[parent_[node]];
      node = parent_[node];
    }
    return node;
  }
  void unite(std::size_t left, std::size_t right) {
    const std::size_t root_l = find(left);
    const std::size_t root_r = find(right);
    if (root_l == root_r) {
      return;
    }
    if (rank_[root_l] < rank_[root_r]) {
      parent_[root_l] = root_r;
    } else if (rank_[root_l] > rank_[root_r]) {
      parent_[root_r] = root_l;
    } else {
      parent_[root_r] = root_l;
      ++rank_[root_l];
    }
  }

 private:
  std::vector<std::size_t> parent_;
  std::vector<std::uint8_t> rank_;
};

struct PreparedDocument {
  std::vector<Token> tokens;
  std::vector<Fingerprint> fingerprints;
  std::unordered_map<std::uint64_t, std::vector<std::int32_t>> positions_by_hash;
  std::unordered_set<std::uint64_t> all_hashes;
  std::unordered_set<std::uint64_t> filtered_hashes;
};

auto build_highlights(const PreparedDocument& left, const PreparedDocument& right,
                      const std::unordered_set<std::uint64_t>& shared_filtered,
                      std::int32_t kgram) -> std::vector<LineHighlight> {
  std::vector<LineHighlight> raw;
  const std::int32_t span = std::max<std::int32_t>(1, kgram - 1);
  for (const std::uint64_t hash : shared_filtered) {
    const auto l_it = left.positions_by_hash.find(hash);
    const auto r_it = right.positions_by_hash.find(hash);
    if (l_it == left.positions_by_hash.end() || r_it == right.positions_by_hash.end()) {
      continue;
    }
    const std::int32_t l_pos = l_it->second.front();
    const std::int32_t r_pos = r_it->second.front();
    const auto l_end_idx =
        std::min<std::size_t>(left.tokens.size() - 1, static_cast<std::size_t>(l_pos + span));
    const auto r_end_idx =
        std::min<std::size_t>(right.tokens.size() - 1, static_cast<std::size_t>(r_pos + span));
    LineHighlight h;
    h.left_start_line = left.tokens[static_cast<std::size_t>(l_pos)].line;
    h.left_end_line = left.tokens[l_end_idx].line;
    h.right_start_line = right.tokens[static_cast<std::size_t>(r_pos)].line;
    h.right_end_line = right.tokens[r_end_idx].line;
    if (h.left_end_line < h.left_start_line) {
      h.left_end_line = h.left_start_line;
    }
    if (h.right_end_line < h.right_start_line) {
      h.right_end_line = h.right_start_line;
    }
    raw.push_back(h);
  }
  std::sort(raw.begin(), raw.end(), [](const LineHighlight& a, const LineHighlight& b) {
    if (a.left_start_line != b.left_start_line) {
      return a.left_start_line < b.left_start_line;
    }
    return a.right_start_line < b.right_start_line;
  });
  std::vector<LineHighlight> merged;
  for (const auto& item : raw) {
    if (!merged.empty()) {
      auto& back = merged.back();
      const bool left_touches = item.left_start_line <= back.left_end_line + HIGHLIGHT_MERGE_GAP;
      const bool right_touches = item.right_start_line <= back.right_end_line + HIGHLIGHT_MERGE_GAP &&
                                 item.right_end_line + HIGHLIGHT_MERGE_GAP >= back.right_start_line;
      if (left_touches && right_touches) {
        back.left_end_line = std::max(back.left_end_line, item.left_end_line);
        back.right_start_line = std::min(back.right_start_line, item.right_start_line);
        back.right_end_line = std::max(back.right_end_line, item.right_end_line);
        continue;
      }
    }
    if (merged.size() >= MAX_HIGHLIGHTS_PER_PAIR) {
      break;
    }
    merged.push_back(item);
  }
  return merged;
}

auto serialize_highlights_json(std::span<const LineHighlight> highlights) -> std::string {
  std::string out = "[";
  for (std::size_t i = 0; i < highlights.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& h = highlights[i];
    out.append("{\"left_start_line\":");
    out.append(std::to_string(h.left_start_line));
    out.append(",\"left_end_line\":");
    out.append(std::to_string(h.left_end_line));
    out.append(",\"right_start_line\":");
    out.append(std::to_string(h.right_start_line));
    out.append(",\"right_end_line\":");
    out.append(std::to_string(h.right_end_line));
    out.push_back('}');
  }
  out.push_back(']');
  return out;
}

auto extract_json_int(std::string_view obj, std::string_view key) -> std::optional<std::int32_t> {
  const std::string needle = "\"" + std::string{key} + "\":";
  const auto found = obj.find(needle);
  if (found == std::string_view::npos) {
    return std::nullopt;
  }
  std::size_t pos = found + needle.size();
  while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t')) {
    ++pos;
  }
  std::size_t end = pos;
  while (end < obj.size() && ((obj[end] >= '0' && obj[end] <= '9') || obj[end] == '-')) {
    ++end;
  }
  std::int32_t val = 0;
  const auto [ptr, ec] = std::from_chars(obj.data() + pos, obj.data() + end, val);
  if (pos == end || ec != std::errc{} || ptr != obj.data() + end) {
    return std::nullopt;
  }
  return val;
}

auto parse_highlights_json(std::string_view json) -> std::vector<LineHighlight> {
  std::vector<LineHighlight> out;
  std::size_t pos = 0;
  while (pos < json.size()) {
    const auto open = json.find('{', pos);
    if (open == std::string_view::npos) {
      break;
    }
    const auto close = json.find('}', open + 1);
    if (close == std::string_view::npos) {
      break;
    }
    const std::string_view obj = json.substr(open, close - open + 1);
    const auto ls = extract_json_int(obj, "left_start_line");
    const auto le = extract_json_int(obj, "left_end_line");
    const auto rs = extract_json_int(obj, "right_start_line");
    const auto re = extract_json_int(obj, "right_end_line");
    if (ls.has_value() && le.has_value() && rs.has_value() && re.has_value()) {
      out.push_back(LineHighlight{*ls, *le, *rs, *re});
    }
    pos = close + 1;
  }
  return out;
}

void pb_append_varint(std::vector<std::byte>& out, std::uint64_t val) {
  while (val >= 0x80U) {
    out.push_back(static_cast<std::byte>((val & 0x7FU) | 0x80U));
    val >>= 7U;
  }
  out.push_back(static_cast<std::byte>(val));
}

void pb_append_tag(std::vector<std::byte>& out, std::uint32_t field_num, std::uint32_t wire_type) {
  pb_append_varint(out, (static_cast<std::uint64_t>(field_num) << 3U) | wire_type);
}

void pb_append_bytes(std::vector<std::byte>& out, std::uint32_t field_num,
                     std::span<const std::byte> data) {
  pb_append_tag(out, field_num, 2U);
  pb_append_varint(out, data.size());
  out.insert(out.end(), data.begin(), data.end());
}

void pb_append_string(std::vector<std::byte>& out, std::uint32_t field_num, std::string_view text) {
  pb_append_bytes(out, field_num, std::as_bytes(std::span<const char>(text.data(), text.size())));
}

void pb_append_int32(std::vector<std::byte>& out, std::uint32_t field_num, std::int32_t value) {
  if (value == 0) {
    return;
  }
  pb_append_tag(out, field_num, 0U);
  pb_append_varint(out, static_cast<std::uint64_t>(static_cast<std::int64_t>(value)));
}

auto require_similarity_reviewer(const authz::ActorContext& actor) -> Result<void> {
  if (actor.kind == authz::ActorKind::unspecified || actor.principal_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "missing actor identity"));
  }
  if (!actor.effective_caps.has(authz::Capability::similarity_review)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "similarity:review capability required"));
  }
  return {};
}

}  // namespace

auto language_to_string(SourceLanguage language) noexcept -> std::string_view {
  switch (language) {
    case SourceLanguage::c:
      return "c";
    case SourceLanguage::cpp:
      return "cpp";
    case SourceLanguage::python:
      return "python";
    case SourceLanguage::java:
      return "java";
    case SourceLanguage::rust:
      return "rust";
  }
  return "";
}

auto parse_language(std::string_view text) -> Result<SourceLanguage> {
  const std::string lower = lower_ascii_copy(text);
  if (lower == "c" || lower == "c17" || lower == "language_id_c17") {
    return SourceLanguage::c;
  }
  if (lower == "cpp" || lower == "c++" || lower == "cpp11" || lower == "cpp14" ||
      lower == "cpp17" || lower == "cpp20" || lower == "cpp23" ||
      lower.starts_with("language_id_cpp")) {
    return SourceLanguage::cpp;
  }
  if (lower == "python" || lower == "py" || lower == "python3" ||
      lower.starts_with("language_id_python3")) {
    return SourceLanguage::python;
  }
  if (lower == "java" || lower == "java_lts" || lower == "language_id_java_lts") {
    return SourceLanguage::java;
  }
  if (lower == "rust" || lower == "rs" || lower == "language_id_rust") {
    return SourceLanguage::rust;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown source language"));
}

auto run_status_to_string(SimilarityRunStatus status) noexcept -> std::string_view {
  switch (status) {
    case SimilarityRunStatus::queued:
      return "queued";
    case SimilarityRunStatus::running:
      return "running";
    case SimilarityRunStatus::completed:
      return "completed";
    case SimilarityRunStatus::failed:
      return "failed";
  }
  return "";
}

auto parse_run_status(std::string_view text) -> Result<SimilarityRunStatus> {
  if (text == "queued") {
    return SimilarityRunStatus::queued;
  }
  if (text == "running") {
    return SimilarityRunStatus::running;
  }
  if (text == "completed") {
    return SimilarityRunStatus::completed;
  }
  if (text == "failed") {
    return SimilarityRunStatus::failed;
  }
  return std::unexpected(Error::make(ErrorCode::internal, "unknown similarity run status"));
}

auto review_status_to_string(SimilarityReviewStatus status) noexcept -> std::string_view {
  switch (status) {
    case SimilarityReviewStatus::unreviewed:
      return "unreviewed";
    case SimilarityReviewStatus::cleared:
      return "cleared";
    case SimilarityReviewStatus::flagged:
      return "flagged";
    case SimilarityReviewStatus::confirmed:
      return "confirmed";
  }
  return "";
}

auto parse_review_status(std::string_view text) -> Result<SimilarityReviewStatus> {
  if (text == "unreviewed") {
    return SimilarityReviewStatus::unreviewed;
  }
  if (text == "cleared") {
    return SimilarityReviewStatus::cleared;
  }
  if (text == "flagged") {
    return SimilarityReviewStatus::flagged;
  }
  if (text == "confirmed") {
    return SimilarityReviewStatus::confirmed;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown review status"));
}

auto normalize_source(SourceLanguage language, std::string_view source,
                      const GrammarRegistry& grammars) -> Result<std::vector<Token>> {
  if (source.size() > MAX_SOURCE_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "source exceeds MAX_SOURCE_BYTES"));
  }
  switch (language) {
    case SourceLanguage::c:
    case SourceLanguage::cpp:
      return normalize_with_tree_sitter(
          source, grammars.c_family != nullptr ? grammars.c_family : tree_sitter_c());
    case SourceLanguage::python:
      if (grammars.python != nullptr) {
        return normalize_with_tree_sitter(source, grammars.python);
      }
      return structural_tokenize(language, source);
    case SourceLanguage::java:
      if (grammars.java != nullptr) {
        return normalize_with_tree_sitter(source, grammars.java);
      }
      return structural_tokenize(language, source);
    case SourceLanguage::rust:
      if (grammars.rust != nullptr) {
        return normalize_with_tree_sitter(source, grammars.rust);
      }
      return structural_tokenize(language, source);
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown language"));
}

auto winnow(std::span<const Token> tokens, std::int32_t kgram, std::int32_t window)
    -> Result<std::vector<Fingerprint>> {
  if (kgram < MIN_WINNOW_PARAMETER || kgram > MAX_WINNOW_PARAMETER ||
      window < MIN_WINNOW_PARAMETER || window > MAX_WINNOW_PARAMETER) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "winnow kgram and window must be in [5, 100]"));
  }
  const std::size_t k = static_cast<std::size_t>(kgram);
  const std::size_t w = static_cast<std::size_t>(window);
  if (tokens.size() < k) {
    return std::vector<Fingerprint>{};
  }

  std::vector<std::uint64_t> token_hashes;
  token_hashes.reserve(tokens.size());
  for (const auto& token : tokens) {
    token_hashes.push_back(fnv1a_64(token.text));
  }

  std::uint64_t high_pow = 1;
  for (std::size_t i = 0; i + 1 < k; ++i) {
    high_pow *= ROLLING_BASE;
  }

  const std::size_t hash_count = tokens.size() - k + 1;
  std::vector<std::uint64_t> kgram_hashes;
  kgram_hashes.reserve(hash_count);
  std::uint64_t rolling = 0;
  for (std::size_t i = 0; i < k; ++i) {
    rolling = rolling * ROLLING_BASE + token_hashes[i];
  }
  kgram_hashes.push_back(rolling);
  for (std::size_t i = k; i < tokens.size(); ++i) {
    rolling -= token_hashes[i - k] * high_pow;
    rolling = rolling * ROLLING_BASE + token_hashes[i];
    kgram_hashes.push_back(rolling);
  }

  std::vector<Fingerprint> fingerprints;
  if (kgram_hashes.size() < w) {
    std::size_t best_idx = 0;
    for (std::size_t i = 1; i < kgram_hashes.size(); ++i) {
      if (kgram_hashes[i] <= kgram_hashes[best_idx]) {
        best_idx = i;
      }
    }
    fingerprints.push_back(Fingerprint{kgram_hashes[best_idx], static_cast<std::int32_t>(best_idx)});
    return fingerprints;
  }

  std::size_t last_selected = std::numeric_limits<std::size_t>::max();
  for (std::size_t start = 0; start + w <= kgram_hashes.size(); ++start) {
    std::size_t best_idx = start;
    for (std::size_t j = start + 1; j < start + w; ++j) {
      if (kgram_hashes[j] <= kgram_hashes[best_idx]) {
        best_idx = j;
      }
    }
    if (best_idx != last_selected) {
      fingerprints.push_back(
          Fingerprint{kgram_hashes[best_idx], static_cast<std::int32_t>(best_idx)});
      last_selected = best_idx;
    }
  }
  return fingerprints;
}

namespace {

constexpr std::string_view SIMILARITY_DEADLINE_MESSAGE = "similarity run deadline exceeded";

auto deadline_expired(std::chrono::steady_clock::time_point deadline) noexcept -> bool {
  return deadline != std::chrono::steady_clock::time_point::max() &&
         std::chrono::steady_clock::now() >= deadline;
}

template <class Sources>
auto analyze_similarity_impl(Sources sources, std::span<const StarterTemplate> templates,
                             const AnalysisOptions& options,
                             std::chrono::steady_clock::time_point deadline)
    -> Result<SimilarityAnalysis> {
  if (sources.size() > MAX_COHORT_SUBMISSIONS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cohort exceeds 500 submissions"));
  }
  if (options.kgram < MIN_WINNOW_PARAMETER || options.kgram > MAX_WINNOW_PARAMETER ||
      options.window < MIN_WINNOW_PARAMETER || options.window > MAX_WINNOW_PARAMETER) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "winnow parameters must be in [5, 100]"));
  }
  if (!std::isfinite(options.min_score_threshold) || options.min_score_threshold < 0.0 ||
      options.min_score_threshold > 1.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "min_score_threshold must be in [0, 1]"));
  }
  if (!std::isfinite(options.boilerplate_df_ratio) || options.boilerplate_df_ratio <= 0.0 ||
      options.boilerplate_df_ratio > 1.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "boilerplate_df_ratio must be in (0, 1]"));
  }

  std::unordered_set<std::string_view> seen_ids;
  for (const auto& src : sources) {
    if (src.submission_id.empty() || src.principal_id.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "submission and principal ids must be non-empty"));
    }
    if (!seen_ids.insert(src.submission_id).second) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "duplicate submission_id in cohort"));
    }
  }

  std::unordered_set<std::uint64_t> template_hashes;
  for (const auto& tpl : templates) {
    if (deadline_expired(deadline)) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, SIMILARITY_DEADLINE_MESSAGE));
    }
    auto tokens = normalize_source(tpl.language, tpl.source, options.grammars);
    if (!tokens.has_value()) {
      return std::unexpected(tokens.error());
    }
    auto fps = winnow(*tokens, options.kgram, options.window);
    if (!fps.has_value()) {
      return std::unexpected(fps.error());
    }
    for (const auto& fp : *fps) {
      template_hashes.insert(fp.hash);
    }
  }

  std::vector<PreparedDocument> docs(sources.size());
  std::unordered_map<std::uint64_t, std::size_t> doc_freq;
  for (std::size_t i = 0; i < sources.size(); ++i) {
    if (deadline_expired(deadline)) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, SIMILARITY_DEADLINE_MESSAGE));
    }
    auto tokens = normalize_source(sources[i].language, sources[i].source, options.grammars);
    if (!tokens.has_value()) {
      return std::unexpected(tokens.error());
    }
    auto fps = winnow(*tokens, options.kgram, options.window);
    if (!fps.has_value()) {
      return std::unexpected(fps.error());
    }
    docs[i].tokens = std::move(*tokens);
    docs[i].fingerprints = std::move(*fps);
    if constexpr (!std::is_const_v<std::remove_reference_t<decltype(sources[i])>>) {
      sources[i].source.clear();
      sources[i].source.shrink_to_fit();
    }
    for (const auto& fp : docs[i].fingerprints) {
      docs[i].positions_by_hash[fp.hash].push_back(fp.position);
      docs[i].all_hashes.insert(fp.hash);
    }
    for (const std::uint64_t hash : docs[i].all_hashes) {
      ++doc_freq[hash];
    }
  }

  const bool apply_df = sources.size() >= MIN_CORPUS_FOR_IDF;
  const double cohort_n = static_cast<double>(sources.size());
  for (std::size_t i = 0; i < docs.size(); ++i) {
    for (const std::uint64_t hash : docs[i].all_hashes) {
      if (template_hashes.contains(hash)) {
        continue;
      }
      if (apply_df) {
        const double ratio = static_cast<double>(doc_freq[hash]) / cohort_n;
        if (ratio > options.boilerplate_df_ratio) {
          continue;
        }
      }
      docs[i].filtered_hashes.insert(hash);
    }
  }

  SimilarityAnalysis analysis;
  for (std::size_t i = 0; i < sources.size(); ++i) {
    for (std::size_t j = i + 1; j < sources.size(); ++j) {
      if (deadline_expired(deadline)) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, SIMILARITY_DEADLINE_MESSAGE));
      }
      if (sources[i].principal_id == sources[j].principal_id) {
        continue;
      }
      std::size_t left_idx = i;
      std::size_t right_idx = j;
      if (sources[left_idx].submission_id > sources[right_idx].submission_id) {
        std::swap(left_idx, right_idx);
      }

      const auto& left_doc = docs[left_idx];
      const auto& right_doc = docs[right_idx];
      if (left_doc.filtered_hashes.empty() || right_doc.filtered_hashes.empty()) {
        continue;
      }

      std::size_t raw_shared = 0;
      const auto& smaller_all =
          (left_doc.all_hashes.size() <= right_doc.all_hashes.size()) ? left_doc.all_hashes
                                                                      : right_doc.all_hashes;
      const auto& larger_all =
          (left_doc.all_hashes.size() <= right_doc.all_hashes.size()) ? right_doc.all_hashes
                                                                      : left_doc.all_hashes;
      for (const std::uint64_t hash : smaller_all) {
        if (larger_all.contains(hash)) {
          ++raw_shared;
        }
      }

      std::unordered_set<std::uint64_t> shared_filtered;
      const auto& smaller_filt =
          (left_doc.filtered_hashes.size() <= right_doc.filtered_hashes.size())
              ? left_doc.filtered_hashes
              : right_doc.filtered_hashes;
      const auto& larger_filt =
          (left_doc.filtered_hashes.size() <= right_doc.filtered_hashes.size())
              ? right_doc.filtered_hashes
              : left_doc.filtered_hashes;
      for (const std::uint64_t hash : smaller_filt) {
        if (larger_filt.contains(hash)) {
          shared_filtered.insert(hash);
        }
      }

      if (shared_filtered.empty()) {
        continue;
      }
      const double denom = static_cast<double>(smaller_filt.size());
      const double score =
          std::clamp(static_cast<double>(shared_filtered.size()) / denom, 0.0, 1.0);
      const double overlap =
          raw_shared > 0
              ? std::clamp(
                    static_cast<double>(shared_filtered.size()) / static_cast<double>(raw_shared),
                    0.0, 1.0)
              : 0.0;
      if (!std::isfinite(score) || score < options.min_score_threshold) {
        continue;
      }

      PairResult pair;
      pair.left_submission_id = sources[left_idx].submission_id;
      pair.right_submission_id = sources[right_idx].submission_id;
      pair.left_principal_id = sources[left_idx].principal_id;
      pair.right_principal_id = sources[right_idx].principal_id;
      pair.similarity_score = score;
      pair.idf_filtered_overlap = overlap;
      pair.highlights = build_highlights(left_doc, right_doc, shared_filtered, options.kgram);
      analysis.pairs.push_back(std::move(pair));
    }
  }

  std::sort(analysis.pairs.begin(), analysis.pairs.end(),
            [](const PairResult& a, const PairResult& b) {
              if (a.similarity_score != b.similarity_score) {
                return a.similarity_score > b.similarity_score;
              }
              if (a.left_submission_id != b.left_submission_id) {
                return a.left_submission_id < b.left_submission_id;
              }
              return a.right_submission_id < b.right_submission_id;
            });
  analysis.qualifying_pair_count = analysis.pairs.size();
  if (analysis.pairs.size() > MAX_PAIRS_PER_RUN) {
    analysis.pairs.resize(MAX_PAIRS_PER_RUN);
  }

  std::vector<std::string> principals;
  std::unordered_map<std::string, std::size_t> principal_index;
  const auto ensure_principal = [&](const std::string& pid) -> std::size_t {
    const auto it = principal_index.find(pid);
    if (it != principal_index.end()) {
      return it->second;
    }
    const std::size_t idx = principals.size();
    principals.push_back(pid);
    principal_index.emplace(pid, idx);
    return idx;
  };
  for (const auto& pair : analysis.pairs) {
    ensure_principal(pair.left_principal_id);
    ensure_principal(pair.right_principal_id);
  }

  if (!principals.empty()) {
    UnionFind uf(principals.size());
    for (const auto& pair : analysis.pairs) {
      uf.unite(principal_index.at(pair.left_principal_id),
               principal_index.at(pair.right_principal_id));
    }
    std::map<std::size_t, std::vector<std::size_t>> components;
    for (std::size_t i = 0; i < principals.size(); ++i) {
      components[uf.find(i)].push_back(i);
    }
    std::unordered_map<std::size_t, std::size_t> root_to_cluster;
    for (const auto& [root, members] : components) {
      if (members.size() < 2) {
        continue;
      }
      ClusterResult cluster;
      cluster.principal_ids.reserve(members.size());
      for (const std::size_t member : members) {
        cluster.principal_ids.push_back(principals[member]);
      }
      std::sort(cluster.principal_ids.begin(), cluster.principal_ids.end());
      root_to_cluster.emplace(root, analysis.clusters.size());
      analysis.clusters.push_back(std::move(cluster));
    }
    for (auto& pair : analysis.pairs) {
      const std::size_t root = uf.find(principal_index.at(pair.left_principal_id));
      const auto it = root_to_cluster.find(root);
      if (it != root_to_cluster.end()) {
        pair.cluster_index = it->second;
        auto& max_score = analysis.clusters[it->second].max_pair_score;
        max_score = std::max(max_score, pair.similarity_score);
      }
    }
  }
  return analysis;
}

}  // namespace

auto analyze_similarity(std::span<const SubmissionSource> sources,
                        std::span<const StarterTemplate> templates,
                        const AnalysisOptions& options) -> Result<SimilarityAnalysis> {
  return analyze_similarity_impl(sources, templates, options,
                                 std::chrono::steady_clock::time_point::max());
}

auto trigger_similarity_run(db::PgTransaction& tx, const authz::ActorContext& actor,
                            const SimilarityRunRequest& request) -> Result<SimilarityRunTicket> {
  auto scope = require_classroom_manager(tx, actor, request.classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  auto assignment = load_assignment(tx, request.assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  if (assignment->classroom_id != scope->classroom_id) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assignment does not belong to classroom"));
  }
  if (request.languages.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "languages must be non-empty"));
  }
  const std::int32_t kgram = request.winnow_kgram.value_or(DEFAULT_WINNOW_KGRAM);
  const std::int32_t window = request.winnow_window.value_or(DEFAULT_WINNOW_WINDOW);
  if (kgram < MIN_WINNOW_PARAMETER || kgram > MAX_WINNOW_PARAMETER ||
      window < MIN_WINNOW_PARAMETER || window > MAX_WINNOW_PARAMETER) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "winnow parameters must be in [5, 100]"));
  }
  if (!std::isfinite(request.min_score_threshold) || request.min_score_threshold < 0.0 ||
      request.min_score_threshold > 1.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "min_score_threshold must be in [0, 1]"));
  }
  if (!is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid actor principal_id"));
  }

  std::vector<std::string> lang_strings;
  lang_strings.reserve(request.languages.size());
  for (const auto lang : request.languages) {
    lang_strings.emplace_back(language_to_string(lang));
  }
  std::sort(lang_strings.begin(), lang_strings.end());
  lang_strings.erase(std::unique(lang_strings.begin(), lang_strings.end()), lang_strings.end());

  const std::string digest_input = scope->classroom_id + "\n" + assignment->assignment_id + "\n" +
                                   format_pg_array(lang_strings) + "\n" +
                                   std::to_string(kgram) + "\n" + std::to_string(window) + "\n" +
                                   format_double(request.min_score_threshold);
  auto claim =
      claim_idempotency(tx, actor, "TriggerSimilarityRun", request.idempotency_key, digest_input);
  if (!claim.has_value()) {
    return std::unexpected(claim.error());
  }
  if (claim->is_replay) {
    const std::array<db::PgParam, 1> status_params{db::PgParam::text(claim->resource_id)};
    auto status_res =
        tx.exec_params("SELECT status FROM similarity_runs WHERE id = $1::uuid", status_params);
    if (!status_res.has_value()) {
      return std::unexpected(status_res.error());
    }
    if (status_res->row_count() == 0) {
      return std::unexpected(Error::make(ErrorCode::not_found, "replayed run not found"));
    }
    auto st = parse_run_status(status_res->text(0, 0));
    if (!st.has_value()) {
      return std::unexpected(st.error());
    }
    return SimilarityRunTicket{claim->resource_id, *st};
  }

  auto lock = tx.acquire_advisory_xact_lock(advisory_key("sim_org:" + scope->organization_id));
  if (!lock.has_value()) {
    return std::unexpected(lock.error());
  }

  const std::array<db::PgParam, 2> stale_params{
      db::PgParam::text(scope->organization_id),
      db::PgParam::int64(STALE_RUN_SECONDS),
  };
  auto swept = tx.exec_params(
      "UPDATE similarity_runs r"
      "   SET status = 'failed'"
      "  FROM classrooms c"
      " WHERE r.classroom_id = c.id"
      "   AND c.organization_id = $1::uuid"
      "   AND r.status IN ('queued', 'running')"
      "   AND r.created_at < now() - make_interval(secs => $2::bigint)",
      stale_params);
  if (!swept.has_value()) {
    return std::unexpected(swept.error());
  }

  const std::array<db::PgParam, 1> active_params{db::PgParam::text(scope->organization_id)};
  auto active_res = tx.exec_params(
      "SELECT count(*)::bigint"
      "  FROM similarity_runs r"
      "  JOIN classrooms c ON c.id = r.classroom_id"
      " WHERE c.organization_id = $1::uuid"
      "   AND r.status IN ('queued', 'running')",
      active_params);
  if (!active_res.has_value()) {
    return std::unexpected(active_res.error());
  }
  auto active_count = parse_db_int64(active_res->text(0, 0));
  if (!active_count.has_value()) {
    return std::unexpected(active_count.error());
  }
  if (*active_count >= static_cast<std::int64_t>(MAX_ACTIVE_RUNS_PER_ORGANIZATION)) {
    return std::unexpected(Error::make(
        ErrorCode::conflict, "organization already has 2 active similarity runs"));
  }

  auto run_id = new_uuid();
  if (!run_id.has_value()) {
    return std::unexpected(run_id.error());
  }
  const std::array<db::PgParam, 8> insert_params{
      db::PgParam::text(*run_id),
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(assignment->assignment_id),
      db::PgParam::text(format_pg_array(lang_strings)),
      db::PgParam::int32(kgram),
      db::PgParam::int32(window),
      db::PgParam::text(format_double(request.min_score_threshold)),
      db::PgParam::text(actor.principal_id),
  };
  auto inserted = tx.exec_params(
      "INSERT INTO similarity_runs ("
      "  id, classroom_id, assignment_id, status, languages, winnow_kgram, winnow_window,"
      "  min_score_threshold, corpus_size, requested_by_principal_id"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3::uuid, 'queued', $4::text[], $5::int, $6::int,"
      "  $7::double precision, 0, $8::uuid"
      ")",
      insert_params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  auto finished = finish_idempotency(tx, *claim, *run_id);
  if (!finished.has_value()) {
    return std::unexpected(finished.error());
  }
  return SimilarityRunTicket{*run_id, SimilarityRunStatus::queued};
}

auto execute_similarity_run_within(db::PgPool& pool, const authz::ActorContext& actor,
                                   std::string_view run_id, std::span<SubmissionSource> sources,
                                   std::span<const StarterTemplate> templates,
                                   std::chrono::steady_clock::time_point deadline,
                                   const GrammarRegistry& grammars)
    -> Result<SimilarityRunSummary> {
  if (actor.kind != authz::ActorKind::service || actor.principal_id.empty() ||
      !actor.effective_caps.has(authz::Capability::similarity_review)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "service actor holding similarity:review required"));
  }
  if (!is_uuid_text(run_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid run_id UUID"));
  }

  std::string classroom_id;
  std::string assignment_id;
  AnalysisOptions options;
  options.grammars = grammars;

  {
    auto conn = pool.acquire();
    if (!conn.has_value()) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx.has_value()) {
      return std::unexpected(tx.error());
    }
    const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
    auto res = tx->exec_params(
        "SELECT classroom_id::text, assignment_id::text, status, winnow_kgram::text,"
        "       winnow_window::text, min_score_threshold::text"
        "  FROM similarity_runs"
        " WHERE id = $1::uuid"
        " FOR UPDATE",
        params);
    if (!res.has_value()) {
      return std::unexpected(res.error());
    }
    if (res->row_count() == 0) {
      return std::unexpected(Error::make(ErrorCode::not_found, "similarity run not found"));
    }
    auto st = parse_run_status(res->text(0, 2));
    if (!st.has_value()) {
      return std::unexpected(st.error());
    }
    if (*st != SimilarityRunStatus::queued) {
      return std::unexpected(Error::make(ErrorCode::conflict, "similarity run is not queued"));
    }
    classroom_id = std::string{res->text(0, 0)};
    assignment_id = std::string{res->text(0, 1)};
    auto kgram = parse_db_int64(res->text(0, 3));
    auto window = parse_db_int64(res->text(0, 4));
    auto threshold = parse_db_double(res->text(0, 5));
    if (!kgram.has_value() || !window.has_value() || !threshold.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed similarity run config"));
    }
    options.kgram = static_cast<std::int32_t>(*kgram);
    options.window = static_cast<std::int32_t>(*window);
    options.min_score_threshold = *threshold;

    std::size_t total_source_bytes = 0;
    bool oversize_source = false;
    for (const auto& src : sources) {
      if (src.source.size() > MAX_SOURCE_BYTES) {
        oversize_source = true;
        break;
      }
      if (src.source.size() > MAX_RUN_COHORT_SOURCE_BYTES - total_source_bytes) {
        total_source_bytes = MAX_RUN_COHORT_SOURCE_BYTES + 1;
        break;
      }
      total_source_bytes += src.source.size();
    }
    const bool too_many_sources = sources.size() > MAX_RUN_COHORT_SOURCES;
    const bool too_many_bytes = total_source_bytes > MAX_RUN_COHORT_SOURCE_BYTES;
    const bool expired = deadline_expired(deadline);
    if (oversize_source || too_many_sources || too_many_bytes || expired) {
      auto failed = tx->exec_params(
          "UPDATE similarity_runs SET status = 'failed' WHERE id = $1::uuid", params);
      if (!failed.has_value()) {
        return std::unexpected(failed.error());
      }
      auto committed = tx->commit();
      if (!committed.has_value()) {
        return std::unexpected(committed.error());
      }
      if (oversize_source) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "similarity source exceeds the " + std::to_string(MAX_SOURCE_BYTES) +
                "-byte per-source limit"));
      }
      if (too_many_sources) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "similarity cohort exceeds the " + std::to_string(MAX_RUN_COHORT_SOURCES) +
                "-source limit"));
      }
      if (too_many_bytes) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "similarity cohort sources exceed the " +
                std::to_string(MAX_RUN_COHORT_SOURCE_BYTES) + "-byte limit"));
      }
      return std::unexpected(
          Error::make(ErrorCode::unavailable, SIMILARITY_DEADLINE_MESSAGE));
    }

    auto running = tx->exec_params(
        "UPDATE similarity_runs SET status = 'running' WHERE id = $1::uuid", params);
    if (!running.has_value()) {
      return std::unexpected(running.error());
    }
    auto committed = tx->commit();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
  }

  const auto fail_run = [&]() -> Result<void> {
    auto conn = pool.acquire();
    if (!conn.has_value()) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx.has_value()) {
      return std::unexpected(tx.error());
    }
    const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
    auto res = tx->exec_params(
        "UPDATE similarity_runs SET status = 'failed'"
        " WHERE id = $1::uuid AND status = 'running'",
        params);
    if (!res.has_value()) {
      return std::unexpected(res.error());
    }
    return tx->commit();
  };

  auto analysis = analyze_similarity_impl(sources, templates, options, deadline);
  if (!analysis.has_value()) {
    auto failed = fail_run();
    if (!failed.has_value()) {
      return std::unexpected(failed.error());
    }
    return std::unexpected(analysis.error());
  }

  auto conn = pool.acquire();
  if (!conn.has_value()) {
    auto failed = fail_run();
    if (!failed.has_value()) {
      return std::unexpected(failed.error());
    }
    return std::unexpected(conn.error());
  }
  auto tx = db::PgTransaction::begin(*conn);
  if (!tx.has_value()) {
    auto failed = fail_run();
    if (!failed.has_value()) {
      return std::unexpected(failed.error());
    }
    return std::unexpected(tx.error());
  }

  const auto fail_with = [&](Error error) -> Result<SimilarityRunSummary> {
    auto failed = fail_run();
    if (!failed.has_value()) {
      return std::unexpected(failed.error());
    }
    return std::unexpected(std::move(error));
  };
  std::vector<std::string> cluster_ids;
  cluster_ids.reserve(analysis->clusters.size());
  for (const auto& cluster : analysis->clusters) {
    auto cid = new_uuid();
    if (!cid.has_value()) {
      return fail_with(cid.error());
    }
    const std::array<db::PgParam, 4> c_params{
        db::PgParam::text(*cid),
        db::PgParam::text(run_id),
        db::PgParam::text(format_pg_array(cluster.principal_ids)),
        db::PgParam::text(format_double(cluster.max_pair_score)),
    };
    auto res = tx->exec_params(
        "INSERT INTO similarity_clusters (id, run_id, principal_ids, max_pair_score)"
        " VALUES ($1::uuid, $2::uuid, $3::uuid[], $4::double precision)",
        c_params);
    if (!res.has_value()) {
      return fail_with(res.error());
    }
    cluster_ids.push_back(std::move(*cid));
  }

  for (const auto& pair : analysis->pairs) {
    auto pid = new_uuid();
    if (!pid.has_value()) {
      return fail_with(pid.error());
    }
    const std::string highlights_json = serialize_highlights_json(pair.highlights);
    const std::array<db::PgParam, 10> p_params{
        db::PgParam::text(*pid),
        db::PgParam::text(run_id),
        pair.cluster_index.has_value() ? db::PgParam::text(cluster_ids[*pair.cluster_index])
                                       : db::PgParam::null(),
        db::PgParam::text(pair.left_submission_id),
        db::PgParam::text(pair.right_submission_id),
        db::PgParam::text(pair.left_principal_id),
        db::PgParam::text(pair.right_principal_id),
        db::PgParam::text(format_double(pair.similarity_score)),
        db::PgParam::text(format_double(pair.idf_filtered_overlap)),
        db::PgParam::text(highlights_json),
    };
    auto res = tx->exec_params(
        "INSERT INTO similarity_pairs ("
        "  id, run_id, cluster_id, left_submission_id, right_submission_id,"
        "  left_principal_id, right_principal_id, similarity_score, idf_filtered_overlap,"
        "  highlights_json"
        ") VALUES ("
        "  $1::uuid, $2::uuid, $3::uuid, $4::uuid, $5::uuid,"
        "  $6::uuid, $7::uuid, $8::double precision, $9::double precision, $10::jsonb"
        ")",
        p_params);
    if (!res.has_value()) {
      return fail_with(res.error());
    }
  }

  const std::array<db::PgParam, 2> done_params{
      db::PgParam::text(run_id),
      db::PgParam::int32(static_cast<std::int32_t>(sources.size())),
  };
  auto done = tx->exec_params(
      "UPDATE similarity_runs"
      "   SET status = 'completed', corpus_size = $2::int, completed_at = now()"
      " WHERE id = $1::uuid AND status = 'running'"
      " RETURNING trunc(extract(epoch from completed_at) * 1000000)::bigint::text",
      done_params);
  if (!done.has_value()) {
    return std::unexpected(done.error());
  }
  if (done->row_count() == 0) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "similarity run is no longer running"));
  }
  auto completed_us = parse_db_int64(done->text(0, 0));
  if (!completed_us.has_value()) {
    return std::unexpected(completed_us.error());
  }
  const std::int64_t completed_sec = *completed_us / MICROS_PER_SECOND;
  const std::int32_t completed_nanos =
      static_cast<std::int32_t>((*completed_us % MICROS_PER_SECOND) * 1000);

  const auto pair_count = static_cast<std::int32_t>(analysis->pairs.size());
  const auto cluster_count = static_cast<std::int32_t>(analysis->clusters.size());

  db::OutboxRecord outbox;
  outbox.aggregate_type = "similarity_run";
  outbox.aggregate_id = std::string{run_id};
  outbox.subject = std::string{SIMILARITY_COMPLETED_SUBJECT};
  outbox.payload_proto_type = std::string{SIMILARITY_COMPLETED_PROTO_TYPE};
  outbox.payload_bytes = encode_similarity_completed_event(
      run_id, classroom_id, assignment_id, pair_count, cluster_count, completed_sec,
      completed_nanos);
  auto enqueued = db::OutboxStore::enqueue(*tx, outbox);
  if (!enqueued.has_value()) {
    return std::unexpected(enqueued.error());
  }

  auto committed = tx->commit();
  if (!committed.has_value()) {
    return std::unexpected(committed.error());
  }

  return SimilarityRunSummary{pair_count, cluster_count, static_cast<std::int32_t>(sources.size())};
}

auto execute_similarity_run(db::PgPool& pool, const authz::ActorContext& actor,
                            std::string_view run_id, std::span<SubmissionSource> sources,
                            std::span<const StarterTemplate> templates,
                            const GrammarRegistry& grammars) -> Result<SimilarityRunSummary> {
  return execute_similarity_run_within(pool, actor, run_id, sources, templates,
                                       std::chrono::steady_clock::time_point::max(), grammars);
}

auto get_similarity_run(db::PgTransaction& tx, const authz::ActorContext& actor,
                        std::string_view run_id, const PageRequest& page)
    -> Result<SimilarityRunView> {
  auto rev = require_similarity_reviewer(actor);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  if (!is_uuid_text(run_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid run_id UUID"));
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  const std::array<db::PgParam, 1> run_params{db::PgParam::text(run_id)};
  auto run_res = tx.exec_params(
      "SELECT id::text, classroom_id::text, assignment_id::text, status, corpus_size::text"
      "  FROM similarity_runs"
      " WHERE id = $1::uuid",
      run_params);
  if (!run_res.has_value()) {
    return std::unexpected(run_res.error());
  }
  if (run_res->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "similarity run not found"));
  }
  const std::string classroom_id{run_res->text(0, 1)};
  auto manager = require_classroom_manager(tx, actor, classroom_id);
  if (!manager.has_value()) {
    return std::unexpected(manager.error());
  }
  auto status = parse_run_status(run_res->text(0, 3));
  auto corpus = parse_db_int64(run_res->text(0, 4));
  if (!status.has_value() || !corpus.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed similarity run row"));
  }

  SimilarityRunView view;
  view.run_id = std::string{run_res->text(0, 0)};
  view.classroom_id = classroom_id;
  view.assignment_id = std::string{run_res->text(0, 2)};
  view.status = *status;
  view.corpus_size = static_cast<std::int32_t>(*corpus);

  const std::array<db::PgParam, 3> pair_params{
      db::PgParam::text(view.run_id),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto pairs_res = tx.exec_params(
      "SELECT id::text, left_submission_id::text, right_submission_id::text,"
      "       left_principal_id::text, right_principal_id::text,"
      "       similarity_score::text, idf_filtered_overlap::text,"
      "       review_status, highlights_json::text"
      "  FROM similarity_pairs"
      " WHERE run_id = $1::uuid"
      " ORDER BY similarity_score DESC, id ASC"
      " LIMIT $2::bigint OFFSET $3::bigint",
      pair_params);
  if (!pairs_res.has_value()) {
    return std::unexpected(pairs_res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(pairs_res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  view.pairs.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    const int row = static_cast<int>(i);
    auto score = parse_db_double(pairs_res->text(row, 5));
    auto overlap = parse_db_double(pairs_res->text(row, 6));
    auto review = parse_review_status(pairs_res->text(row, 7));
    if (!score.has_value() || !overlap.has_value() || !review.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed similarity pair row"));
    }
    StoredPair pair;
    pair.pair_id = std::string{pairs_res->text(row, 0)};
    pair.left_submission_id = std::string{pairs_res->text(row, 1)};
    pair.right_submission_id = std::string{pairs_res->text(row, 2)};
    pair.left_principal_id = std::string{pairs_res->text(row, 3)};
    pair.right_principal_id = std::string{pairs_res->text(row, 4)};
    pair.similarity_score = *score;
    pair.idf_filtered_overlap = *overlap;
    pair.review_status = *review;
    pair.highlights = parse_highlights_json(pairs_res->text(row, 8));
    view.pairs.push_back(std::move(pair));
  }
  view.page_info = make_page_info(*window, fetched);

  auto clusters_res = tx.exec_params(
      "SELECT id::text, principal_ids::text, max_pair_score::text"
      "  FROM similarity_clusters"
      " WHERE run_id = $1::uuid"
      " ORDER BY max_pair_score DESC, id ASC",
      run_params);
  if (!clusters_res.has_value()) {
    return std::unexpected(clusters_res.error());
  }
  view.clusters.reserve(static_cast<std::size_t>(clusters_res->row_count()));
  for (int row = 0; row < clusters_res->row_count(); ++row) {
    auto max_score = parse_db_double(clusters_res->text(row, 2));
    if (!max_score.has_value()) {
      return std::unexpected(max_score.error());
    }
    StoredCluster cluster;
    cluster.cluster_id = std::string{clusters_res->text(row, 0)};
    cluster.principal_ids = parse_pg_array(clusters_res->text(row, 1));
    cluster.max_pair_score = *max_score;
    view.clusters.push_back(std::move(cluster));
  }
  return view;
}

auto record_similarity_review_decision(db::PgTransaction& tx, const authz::ActorContext& actor,
                                       std::string_view pair_id, SimilarityReviewStatus status,
                                       std::string_view note) -> Result<void> {
  auto rev = require_similarity_reviewer(actor);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  if (!is_uuid_text(pair_id) || !is_uuid_text(actor.principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid UUID argument"));
  }
  if (status == SimilarityReviewStatus::unreviewed) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "review decision cannot be unreviewed"));
  }
  if (note.size() > MAX_REVIEW_NOTE_BYTES || note.find('\0') != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid review note"));
  }
  const std::array<db::PgParam, 1> lookup_params{db::PgParam::text(pair_id)};
  auto lookup = tx.exec_params(
      "SELECT r.classroom_id::text"
      "  FROM similarity_pairs p"
      "  JOIN similarity_runs r ON r.id = p.run_id"
      " WHERE p.id = $1::uuid",
      lookup_params);
  if (!lookup.has_value()) {
    return std::unexpected(lookup.error());
  }
  if (lookup->row_count() == 0) {
    return std::unexpected(Error::make(ErrorCode::not_found, "similarity pair not found"));
  }
  auto manager = require_classroom_manager(tx, actor, lookup->text(0, 0));
  if (!manager.has_value()) {
    return std::unexpected(manager.error());
  }
  const std::array<db::PgParam, 4> update_params{
      db::PgParam::text(pair_id),
      db::PgParam::text(review_status_to_string(status)),
      db::PgParam::text(note),
      db::PgParam::text(actor.principal_id),
  };
  auto updated = tx.exec_params(
      "UPDATE similarity_pairs"
      "   SET review_status = $2, review_note = $3,"
      "       reviewed_by_principal_id = $4::uuid, reviewed_at = now()"
      " WHERE id = $1::uuid",
      update_params);
  if (!updated.has_value()) {
    return std::unexpected(updated.error());
  }
  return {};
}

auto list_similarity_runs(db::PgTransaction& tx, const authz::ActorContext& actor,
                          std::string_view classroom_id, std::string_view assignment_id,
                          const PageRequest& page) -> Result<SimilarityRunListPage> {
  auto rev = require_similarity_reviewer(actor);
  if (!rev.has_value()) {
    return std::unexpected(rev.error());
  }
  auto scope = require_classroom_manager(tx, actor, classroom_id);
  if (!scope.has_value()) {
    return std::unexpected(scope.error());
  }
  if (!assignment_id.empty() && !is_uuid_text(assignment_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid assignment_id UUID"));
  }
  auto window = resolve_page(page);
  if (!window.has_value()) {
    return std::unexpected(window.error());
  }
  const std::array<db::PgParam, 4> params{
      db::PgParam::text(scope->classroom_id),
      db::PgParam::text(assignment_id),
      db::PgParam::int64(static_cast<std::int64_t>(window->limit) + 1),
      db::PgParam::int64(window->offset),
  };
  auto res = tx.exec_params(
      "SELECT r.id::text, r.classroom_id::text, r.assignment_id::text, r.status,"
      "       r.corpus_size::text,"
      "       (SELECT count(*) FROM similarity_pairs p WHERE p.run_id = r.id)::text,"
      "       (SELECT count(*) FROM similarity_clusters c WHERE c.run_id = r.id)::text,"
      "       trunc(extract(epoch from r.created_at) * 1000000)::bigint::text,"
      "       CASE WHEN r.completed_at IS NULL THEN NULL"
      "            ELSE trunc(extract(epoch from r.completed_at) * 1000000)::bigint::text END"
      "  FROM similarity_runs r"
      " WHERE r.classroom_id = $1::uuid"
      "   AND ($2 = '' OR r.assignment_id::text = $2)"
      " ORDER BY r.created_at DESC, r.id DESC"
      " LIMIT $3::bigint OFFSET $4::bigint",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  const std::size_t fetched = static_cast<std::size_t>(res->row_count());
  const std::size_t keep = std::min(fetched, static_cast<std::size_t>(window->limit));
  SimilarityRunListPage out;
  out.runs.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    const int row = static_cast<int>(i);
    auto status = parse_run_status(res->text(row, 3));
    auto corpus = parse_db_int64(res->text(row, 4));
    auto pairs = parse_db_int64(res->text(row, 5));
    auto clusters = parse_db_int64(res->text(row, 6));
    auto created = parse_db_int64(res->text(row, 7));
    if (!status.has_value() || !corpus.has_value() || !pairs.has_value() ||
        !clusters.has_value() || !created.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed similarity run row"));
    }
    SimilarityRunListItem item;
    item.run_id = std::string{res->text(row, 0)};
    item.classroom_id = std::string{res->text(row, 1)};
    item.assignment_id = std::string{res->text(row, 2)};
    item.status = *status;
    item.corpus_size = static_cast<std::int32_t>(*corpus);
    item.pair_count = static_cast<std::int32_t>(*pairs);
    item.cluster_count = static_cast<std::int32_t>(*clusters);
    item.created_at_us = *created;
    if (!res->is_null(row, 8)) {
      auto completed = parse_db_int64(res->text(row, 8));
      if (!completed.has_value()) {
        return std::unexpected(completed.error());
      }
      item.completed_at_us = *completed;
    }
    out.runs.push_back(std::move(item));
  }
  out.page_info = make_page_info(*window, fetched);
  return out;
}

auto mark_similarity_run_failed(db::PgTransaction& tx, std::string_view run_id) -> Result<void> {
  if (!is_uuid_text(run_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid run_id UUID"));
  }
  const std::array<db::PgParam, 1> params{db::PgParam::text(run_id)};
  auto res = tx.exec_params(
      "UPDATE similarity_runs SET status = 'failed'"
      " WHERE id = $1::uuid AND status IN ('queued', 'running')",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto encode_similarity_completed_event(std::string_view run_id, std::string_view classroom_id,
                                       std::string_view assignment_id, std::int32_t pair_count,
                                       std::int32_t cluster_count,
                                       std::int64_t completed_at_seconds,
                                       std::int32_t completed_at_nanos) -> std::vector<std::byte> {
  std::vector<std::byte> payload;
  pb_append_string(payload, 1U, run_id);
  pb_append_string(payload, 2U, classroom_id);
  pb_append_string(payload, 3U, assignment_id);
  pb_append_int32(payload, 4U, pair_count);
  pb_append_int32(payload, 5U, cluster_count);
  std::vector<std::byte> ts_msg;
  if (completed_at_seconds != 0) {
    pb_append_tag(ts_msg, 1U, 0U);
    pb_append_varint(ts_msg, static_cast<std::uint64_t>(completed_at_seconds));
  }
  pb_append_int32(ts_msg, 2U, completed_at_nanos);
  pb_append_bytes(payload, 6U, ts_msg);
  return payload;
}

}  // namespace cms::classroom
