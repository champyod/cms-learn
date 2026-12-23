#include <cms/bank/mathml_sanitizer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::bank {
namespace {

using Names = std::span<const std::string_view>;

constexpr auto HTML_TAGS = std::to_array<std::string_view>({
    "p",     "h1",    "h2",    "h3",    "h4",   "h5",    "h6",   "ul",  "ol",   "li",
    "pre",   "code",  "blockquote", "strong", "em", "table", "thead", "tbody", "tr", "th",
    "td",    "br",    "hr",    "a",     "span", "div",   "sub",  "sup", "section"});

constexpr auto MATH_TAGS = std::to_array<std::string_view>({
    "math",   "mi",     "mn",     "mo",     "mtext",     "mspace",     "mrow",   "mfrac",
    "msqrt",  "mroot",  "msub",   "msup",   "msubsup",   "munder",     "mover",  "munderover",
    "mtable", "mtr",    "mtd",    "mstyle", "mpadded",   "mphantom",   "menclose", "semantics"});

constexpr auto VOID_TAGS = std::to_array<std::string_view>({"br", "hr", "mspace"});

constexpr auto DROP_WITH_CONTENT = std::to_array<std::string_view>({
    "script", "style",   "iframe",   "object",   "embed",         "svg",      "form",
    "textarea", "title", "noscript", "template", "head",          "select",   "button",
    "option", "applet",  "frame",    "frameset", "audio",         "video",    "canvas",
    "annotation-xml", "foreignobject", "xmp", "noembed", "noframes", "plaintext", "math-svg",
    "dialog"});

constexpr auto RAW_TEXT_TAGS = std::to_array<std::string_view>({"script", "style", "textarea", "title",
                                                        "xmp",    "noembed", "noframes"});

constexpr auto MATH_VARIANTS = std::to_array<std::string_view>({
    "normal",        "bold",         "italic",           "bold-italic",       "double-struck",
    "script",        "bold-script",  "fraktur",          "bold-fraktur",      "sans-serif",
    "bold-sans-serif", "sans-serif-italic", "monospace"});

constexpr auto BOOLEAN_MO_ATTRIBUTES = std::to_array<std::string_view>({
    "stretchy", "fence", "separator", "symmetric", "largeop", "movablelimits"});

constexpr auto HTML_CLASS_TAGS = std::to_array<std::string_view>({"pre", "code", "span"});

[[nodiscard]] auto contains(Names names, std::string_view name) noexcept -> bool {
  return std::ranges::find(names, name) != names.end();
}

[[nodiscard]] constexpr auto is_ascii_alpha(char ch) noexcept -> bool {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

[[nodiscard]] constexpr auto is_ascii_digit(char ch) noexcept -> bool {
  return ch >= '0' && ch <= '9';
}

[[nodiscard]] constexpr auto is_ascii_space(char ch) noexcept -> bool {
  return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
}

[[nodiscard]] constexpr auto to_ascii_lower(char ch) noexcept -> char {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

[[nodiscard]] auto lowercase(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    out.push_back(to_ascii_lower(ch));
  }
  return out;
}

[[nodiscard]] auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

void append_utf8(std::string& out, char32_t code_point) {
  if (code_point < 0x80U) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else if (code_point < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  }
}

[[nodiscard]] auto is_text_code_point(char32_t cp) noexcept -> bool {
  if (cp == U'\t' || cp == U'\n' || cp == U'\r') {
    return true;
  }
  if (cp < 0x20U || (cp >= 0x7FU && cp <= 0x9FU)) {
    return false;
  }
  if (cp >= 0xD800U && cp <= 0xDFFFU) {
    return false;
  }
  if ((cp >= 0xFDD0U && cp <= 0xFDEFU) || (cp & 0xFFFEU) == 0xFFFEU) {
    return false;
  }
  return cp <= 0x10FFFFU;
}

struct DecodedEntity {
  char32_t code_point{0};
  std::size_t length{0};
};

[[nodiscard]] auto parse_numeric_entity(std::string_view text, std::size_t pos)
    -> std::optional<DecodedEntity> {
  std::size_t i = pos + 2;
  std::uint32_t base = 10;
  if (i < text.size() && (text[i] == 'x' || text[i] == 'X')) {
    base = 16;
    ++i;
  }
  const std::size_t first = i;
  std::uint32_t value = 0;
  while (i < text.size() && i - first < 8) {
    const char ch = text[i];
    std::uint32_t digit = 0;
    if (is_ascii_digit(ch)) {
      digit = static_cast<std::uint32_t>(ch - '0');
    } else if (base == 16 && ch >= 'a' && ch <= 'f') {
      digit = static_cast<std::uint32_t>(ch - 'a' + 10);
    } else if (base == 16 && ch >= 'A' && ch <= 'F') {
      digit = static_cast<std::uint32_t>(ch - 'A' + 10);
    } else {
      break;
    }
    value = value * base + digit;
    ++i;
  }
  if (i == first || i >= text.size() || text[i] != ';') {
    return std::nullopt;
  }
  return DecodedEntity{static_cast<char32_t>(value), i + 1 - pos};
}

[[nodiscard]] auto parse_entity(std::string_view text, std::size_t pos)
    -> std::optional<DecodedEntity> {
  if (pos + 2 < text.size() && text[pos + 1] == '#') {
    return parse_numeric_entity(text, pos);
  }
  struct Named {
    std::string_view name;
    char32_t code_point;
  };
  static constexpr std::array<Named, 11> NAMED{{{"&amp;", U'&'},
                                                {"&lt;", U'<'},
                                                {"&gt;", U'>'},
                                                {"&quot;", U'"'},
                                                {"&apos;", U'\''},
                                                {"&nbsp;", 0xA0U},
                                                {"&colon;", U':'},
                                                {"&Tab;", U'\t'},
                                                {"&NewLine;", U'\n'},
                                                {"&lpar;", U'('},
                                                {"&rpar;", U')'}}};
  const std::string_view rest = text.substr(pos);
  for (const auto& entry : NAMED) {
    if (rest.starts_with(entry.name)) {
      return DecodedEntity{entry.code_point, entry.name.size()};
    }
  }
  return std::nullopt;
}

[[nodiscard]] auto decode_entities(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '&') {
      if (const auto entity = parse_entity(text, i); entity.has_value()) {
        if (is_text_code_point(entity->code_point)) {
          append_utf8(out, entity->code_point);
        }
        i += entity->length;
        continue;
      }
    }
    const auto byte = static_cast<unsigned char>(text[i]);
    if (byte < 0x20U && text[i] != '\t' && text[i] != '\n' && text[i] != '\r') {
      ++i;
      continue;
    }
    out.push_back(text[i]);
    ++i;
  }
  return out;
}

void append_escaped(std::string& out, std::string_view text) {
  for (const char ch : text) {
    switch (ch) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
}

[[nodiscard]] auto escape_html(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  append_escaped(out, text);
  return out;
}

[[nodiscard]] auto trim_ascii(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && is_ascii_space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && is_ascii_space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

[[nodiscard]] auto safe_url(std::string_view decoded) -> std::optional<std::string> {
  const std::string_view trimmed = trim_ascii(decoded);
  if (trimmed.empty() || trimmed.size() > 2048) {
    return std::nullopt;
  }
  for (const char ch : trimmed) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || byte == 0x7FU || ch == '\\' || ch == '"' || ch == '<' || ch == '>') {
      return std::nullopt;
    }
  }
  const std::string head = lowercase(trimmed.substr(0, 7));
  const bool is_allowed = trimmed.front() == '#' || head.starts_with("https:") ||
                          head.starts_with("http:") || head.starts_with("mailto:");
  if (!is_allowed) {
    return std::nullopt;
  }
  return std::string{trimmed};
}

[[nodiscard]] auto is_token_list(std::string_view value, std::size_t max_tokens) -> bool {
  std::size_t tokens = 0;
  std::size_t length = 0;
  for (std::size_t i = 0; i <= value.size(); ++i) {
    const bool is_end = i == value.size() || value[i] == ' ';
    if (is_end) {
      if (length == 0 || length > 64) {
        return false;
      }
      ++tokens;
      length = 0;
      continue;
    }
    const char ch = value[i];
    if (!(is_ascii_alpha(ch) || is_ascii_digit(ch) || ch == '_' || ch == '-')) {
      return false;
    }
    ++length;
  }
  return tokens <= max_tokens;
}

[[nodiscard]] auto is_language_tag(std::string_view value) noexcept -> bool {
  if (value.size() < 2 || value.size() > 35) {
    return false;
  }
  return std::ranges::all_of(
      value, [](char ch) { return is_ascii_alpha(ch) || is_ascii_digit(ch) || ch == '-'; });
}

[[nodiscard]] auto is_small_integer(std::string_view value) noexcept -> bool {
  return !value.empty() && value.size() <= 3 && std::ranges::all_of(value, is_ascii_digit);
}

[[nodiscard]] auto is_math_length(std::string_view value) noexcept -> bool {
  std::size_t i = 0;
  if (i < value.size() && value[i] == '-') {
    ++i;
  }
  const std::size_t int_start = i;
  while (i < value.size() && is_ascii_digit(value[i])) {
    ++i;
  }
  if (i == int_start || i - int_start > 3) {
    return false;
  }
  if (i < value.size() && value[i] == '.') {
    ++i;
    const std::size_t frac_start = i;
    while (i < value.size() && is_ascii_digit(value[i])) {
      ++i;
    }
    if (i == frac_start || i - frac_start > 3) {
      return false;
    }
  }
  const std::string_view unit = value.substr(i);
  return unit.empty() || unit == "em" || unit == "ex" || unit == "px" || unit == "pt" ||
         unit == "rem";
}

[[nodiscard]] auto is_boolean_word(std::string_view value) noexcept -> bool {
  return value == "true" || value == "false";
}

struct Attribute {
  std::string name;
  std::string value;
};

[[nodiscard]] auto accept_attribute(std::string_view tag, std::string_view name,
                                    std::string_view value, bool is_math) -> bool {
  if (is_math) {
    if (name == "display") {
      return tag == "math" && (value == "inline" || value == "block");
    }
    if (name == "mathvariant") {
      return (tag == "mi" || tag == "mn" || tag == "mo" || tag == "mtext" || tag == "mstyle") &&
             contains(MATH_VARIANTS, value);
    }
    if (name == "displaystyle") {
      return tag == "mstyle" && is_boolean_word(value);
    }
    if (tag == "mo" && contains(BOOLEAN_MO_ATTRIBUTES, name)) {
      return is_boolean_word(value);
    }
    if (tag == "mo" && name == "form") {
      return value == "prefix" || value == "infix" || value == "postfix";
    }
    if (tag == "mspace" && (name == "width" || name == "height" || name == "depth")) {
      return is_math_length(value);
    }
    if (tag == "mtd" && (name == "columnspan" || name == "rowspan")) {
      return is_small_integer(value);
    }
    if ((tag == "mover" || tag == "munderover") && name == "accent") {
      return is_boolean_word(value);
    }
    if ((tag == "munder" || tag == "munderover") && name == "accentunder") {
      return is_boolean_word(value);
    }
    return false;
  }
  if (name == "lang") {
    return is_language_tag(value);
  }
  if (name == "class") {
    return contains(HTML_CLASS_TAGS, tag) && is_token_list(value, 8);
  }
  if ((tag == "td" || tag == "th") && (name == "colspan" || name == "rowspan")) {
    return is_small_integer(value);
  }
  if (tag == "a" && name == "title") {
    return value.size() <= 512;
  }
  return false;
}

struct ParsedTag {
  std::string name;
  std::vector<Attribute> attributes;
  std::size_t end{0};
  bool is_complete{false};
};

[[nodiscard]] auto parse_start_tag(std::string_view html, std::size_t pos) -> ParsedTag {
  ParsedTag tag;
  std::size_t i = pos + 1;
  while (i < html.size() && !is_ascii_space(html[i]) && html[i] != '>' && html[i] != '/') {
    tag.name.push_back(to_ascii_lower(html[i]));
    ++i;
  }
  while (i < html.size()) {
    while (i < html.size() && (is_ascii_space(html[i]) || html[i] == '/')) {
      ++i;
    }
    if (i >= html.size()) {
      break;
    }
    if (html[i] == '>') {
      tag.end = i + 1;
      tag.is_complete = true;
      return tag;
    }
    std::string attr_name;
    while (i < html.size() && !is_ascii_space(html[i]) && html[i] != '=' && html[i] != '>' &&
           html[i] != '/') {
      attr_name.push_back(to_ascii_lower(html[i]));
      ++i;
    }
    while (i < html.size() && is_ascii_space(html[i])) {
      ++i;
    }
    std::string attr_value;
    if (i < html.size() && html[i] == '=') {
      ++i;
      while (i < html.size() && is_ascii_space(html[i])) {
        ++i;
      }
      if (i < html.size() && (html[i] == '"' || html[i] == '\'')) {
        const char quote = html[i];
        const std::size_t close = html.find(quote, i + 1);
        if (close == std::string_view::npos) {
          break;
        }
        attr_value.assign(html.substr(i + 1, close - i - 1));
        i = close + 1;
      } else {
        const std::size_t start = i;
        while (i < html.size() && !is_ascii_space(html[i]) && html[i] != '>') {
          ++i;
        }
        attr_value.assign(html.substr(start, i - start));
      }
    }
    if (attr_name.empty()) {
      ++i;
      continue;
    }
    const bool is_duplicate = std::ranges::any_of(
        tag.attributes, [&](const Attribute& existing) { return existing.name == attr_name; });
    if (!is_duplicate) {
      tag.attributes.push_back(Attribute{std::move(attr_name), std::move(attr_value)});
    }
  }
  tag.end = html.size();
  tag.is_complete = false;
  return tag;
}

class HtmlSanitizer {
 public:
  explicit HtmlSanitizer(std::string_view html) : html_(html), lower_(lowercase(html)) {}

  [[nodiscard]] auto run() -> Result<std::string> {
    out_.reserve(html_.size());
    std::size_t i = 0;
    while (i < html_.size()) {
      if (html_[i] != '<') {
        const std::size_t next = html_.find('<', i);
        const std::size_t stop = next == std::string_view::npos ? html_.size() : next;
        append_escaped_text(html_.substr(i, stop - i));
        i = stop;
        continue;
      }
      auto advanced = handle_markup(i);
      if (!advanced.has_value()) {
        return std::unexpected(advanced.error());
      }
      i = *advanced;
    }
    while (!stack_.empty()) {
      close_top();
    }
    return std::move(out_);
  }

 private:
  void append_escaped_text(std::string_view raw) {
    const std::string decoded = decode_entities(raw);
    for (const char ch : decoded) {
      if (ch == '&') {
        out_ += "&amp;";
      } else if (ch == '<') {
        out_ += "&lt;";
      } else if (ch == '>') {
        out_ += "&gt;";
      } else {
        out_.push_back(ch);
      }
    }
  }

  [[nodiscard]] auto handle_markup(std::size_t pos) -> Result<std::size_t> {
    if (html_.substr(pos).starts_with("<!--")) {
      const std::size_t close = html_.find("-->", pos + 4);
      return close == std::string_view::npos ? html_.size() : close + 3;
    }
    const std::size_t after = pos + 1;
    if (after >= html_.size()) {
      out_ += "&lt;";
      return html_.size();
    }
    const char next = html_[after];
    if (next == '!' || next == '?') {
      return skip_past_gt(pos);
    }
    if (next == '/') {
      if (after + 1 < html_.size() && is_ascii_alpha(html_[after + 1])) {
        return handle_close_tag(pos);
      }
      return skip_past_gt(pos);
    }
    if (is_ascii_alpha(next)) {
      return handle_open_tag(pos);
    }
    out_ += "&lt;";
    return pos + 1;
  }

  [[nodiscard]] auto skip_past_gt(std::size_t pos) const -> std::size_t {
    const std::size_t close = html_.find('>', pos);
    return close == std::string_view::npos ? html_.size() : close + 1;
  }

  [[nodiscard]] auto handle_close_tag(std::size_t pos) -> Result<std::size_t> {
    std::size_t i = pos + 2;
    std::string name;
    while (i < html_.size() && !is_ascii_space(html_[i]) && html_[i] != '>' && html_[i] != '/') {
      name.push_back(to_ascii_lower(html_[i]));
      ++i;
    }
    const std::size_t resume = skip_past_gt(i);
    if (contains(VOID_TAGS, name)) {
      return resume;
    }
    const auto found = std::ranges::find_if(
        stack_.rbegin(), stack_.rend(), [&](const std::string& open) { return open == name; });
    if (found == stack_.rend()) {
      return resume;
    }
    const auto depth = static_cast<std::size_t>(std::distance(found, stack_.rend()));
    while (stack_.size() >= depth) {
      close_top();
    }
    return resume;
  }

  [[nodiscard]] auto handle_open_tag(std::size_t pos) -> Result<std::size_t> {
    ParsedTag tag = parse_start_tag(html_, pos);
    if (!tag.is_complete) {
      return html_.size();
    }
    if (tag.name == "input") {
      return tag.end;
    }
    if (contains(DROP_WITH_CONTENT, tag.name)) {
      return skip_element(tag.name, tag.end);
    }
    const bool is_math_tag = contains(MATH_TAGS, tag.name);
    const bool is_html_tag = contains(HTML_TAGS, tag.name);
    const bool is_allowed = in_math_ ? (is_math_tag && tag.name != "math")
                                     : (is_html_tag || tag.name == "math");
    if (!is_allowed) {
      return tag.end;
    }
    const bool is_void = contains(VOID_TAGS, tag.name);
    if (!is_void && stack_.size() >= MAX_HTML_NESTING_DEPTH) {
      return std::unexpected(invalid("html nesting exceeds the allowed depth"));
    }
    emit_open(tag, is_void);
    if (!is_void) {
      stack_.push_back(tag.name);
      if (tag.name == "math") {
        in_math_ = true;
      }
    }
    return tag.end;
  }

  void emit_open(const ParsedTag& tag, bool is_void) {
    out_.push_back('<');
    out_ += tag.name;
    for (const auto& attribute : tag.attributes) {
      emit_attribute(tag.name, attribute);
    }
    if (tag.name == "a") {
      out_ += " rel=\"noopener noreferrer\"";
    }
    if (is_void && tag.name == "mspace") {
      out_ += "/>";
    } else {
      out_.push_back('>');
    }
  }

  void emit_attribute(const std::string& tag_name, const Attribute& attribute) {
    const std::string value = decode_entities(attribute.value);
    if (tag_name == "a" && attribute.name == "href") {
      if (const auto url = safe_url(value); url.has_value()) {
        out_ += " href=\"";
        append_escaped(out_, *url);
        out_.push_back('"');
      }
      return;
    }
    if (!accept_attribute(tag_name, attribute.name, value, in_math_ || tag_name == "math")) {
      return;
    }
    const bool has_control = std::ranges::any_of(value, [](char ch) {
      return static_cast<unsigned char>(ch) < 0x20U || ch == '\x7f';
    });
    if (has_control) {
      return;
    }
    out_.push_back(' ');
    out_ += attribute.name;
    out_ += "=\"";
    append_escaped(out_, value);
    out_.push_back('"');
  }

  void close_top() {
    out_ += "</";
    out_ += stack_.back();
    out_.push_back('>');
    if (stack_.back() == "math") {
      in_math_ = false;
    }
    stack_.pop_back();
  }

  [[nodiscard]] auto find_tag_boundary(std::string_view name, std::size_t from,
                                       bool is_closing) const -> std::size_t {
    std::string needle = is_closing ? "</" : "<";
    needle += name;
    std::size_t at = from;
    while (true) {
      at = lower_.find(needle, at);
      if (at == std::string::npos) {
        return std::string::npos;
      }
      const std::size_t after = at + needle.size();
      if (after >= lower_.size() || is_ascii_space(lower_[after]) || lower_[after] == '>' ||
          lower_[after] == '/') {
        return at;
      }
      at = after;
    }
  }

  [[nodiscard]] auto skip_element(std::string_view name, std::size_t from) const -> std::size_t {
    if (name == "plaintext") {
      return html_.size();
    }
    if (contains(RAW_TEXT_TAGS, name)) {
      const std::size_t close = find_tag_boundary(name, from, true);
      return close == std::string::npos ? html_.size() : skip_past_gt(close);
    }
    std::size_t depth = 1;
    std::size_t at = from;
    while (depth > 0) {
      const std::size_t open = find_tag_boundary(name, at, false);
      const std::size_t close = find_tag_boundary(name, at, true);
      if (close == std::string::npos) {
        return html_.size();
      }
      if (open != std::string::npos && open < close) {
        ++depth;
        at = open + 1;
        continue;
      }
      --depth;
      at = skip_past_gt(close);
    }
    return at;
  }

  std::string_view html_;
  std::string lower_;
  std::string out_;
  std::vector<std::string> stack_;
  bool in_math_{false};
};

struct Symbol {
  std::string_view name;
  std::string_view glyph;
};

constexpr auto GREEK = std::to_array<Symbol>({{"alpha", "\u03B1"},   {"beta", "\u03B2"},
                                        {"gamma", "\u03B3"},   {"delta", "\u03B4"},
                                        {"epsilon", "\u03F5"}, {"varepsilon", "\u03B5"},
                                        {"zeta", "\u03B6"},    {"eta", "\u03B7"},
                                        {"theta", "\u03B8"},   {"vartheta", "\u03D1"},
                                        {"iota", "\u03B9"},    {"kappa", "\u03BA"},
                                        {"lambda", "\u03BB"},  {"mu", "\u03BC"},
                                        {"nu", "\u03BD"},      {"xi", "\u03BE"},
                                        {"pi", "\u03C0"},      {"rho", "\u03C1"},
                                        {"sigma", "\u03C3"},   {"tau", "\u03C4"},
                                        {"upsilon", "\u03C5"}, {"phi", "\u03D5"},
                                        {"varphi", "\u03C6"},  {"chi", "\u03C7"},
                                        {"psi", "\u03C8"},     {"omega", "\u03C9"},
                                        {"Gamma", "\u0393"},   {"Delta", "\u0394"},
                                        {"Theta", "\u0398"},   {"Lambda", "\u039B"},
                                        {"Xi", "\u039E"},      {"Pi", "\u03A0"},
                                        {"Sigma", "\u03A3"},   {"Upsilon", "\u03A5"},
                                        {"Phi", "\u03A6"},     {"Psi", "\u03A8"},
                                        {"Omega", "\u03A9"},   {"infty", "\u221E"},
                                        {"emptyset", "\u2205"}, {"partial", "\u2202"},
                                        {"nabla", "\u2207"},   {"forall", "\u2200"},
                                        {"exists", "\u2203"},  {"ell", "\u2113"},
                                        {"aleph", "\u2135"},   {"hbar", "\u210F"},
                                        {"prime", "\u2032"},   {"angle", "\u2220"},
                                        {"top", "\u22A4"}});

constexpr auto OPERATORS = std::to_array<Symbol>({{"le", "\u2264"},        {"leq", "\u2264"},
                                            {"ge", "\u2265"},        {"geq", "\u2265"},
                                            {"ne", "\u2260"},        {"neq", "\u2260"},
                                            {"times", "\u00D7"},     {"cdot", "\u22C5"},
                                            {"div", "\u00F7"},       {"pm", "\u00B1"},
                                            {"mp", "\u2213"},        {"approx", "\u2248"},
                                            {"equiv", "\u2261"},     {"sim", "\u223C"},
                                            {"in", "\u2208"},        {"notin", "\u2209"},
                                            {"subset", "\u2282"},    {"subseteq", "\u2286"},
                                            {"supset", "\u2283"},    {"supseteq", "\u2287"},
                                            {"cup", "\u222A"},       {"cap", "\u2229"},
                                            {"setminus", "\u2216"},  {"to", "\u2192"},
                                            {"rightarrow", "\u2192"}, {"leftarrow", "\u2190"},
                                            {"leftrightarrow", "\u2194"}, {"Rightarrow", "\u21D2"},
                                            {"Leftarrow", "\u21D0"}, {"Leftrightarrow", "\u21D4"},
                                            {"implies", "\u21D2"},   {"iff", "\u21D4"},
                                            {"neg", "\u00AC"},       {"land", "\u2227"},
                                            {"lor", "\u2228"},       {"oplus", "\u2295"},
                                            {"otimes", "\u2297"},    {"ldots", "\u2026"},
                                            {"dots", "\u2026"},      {"cdots", "\u22EF"},
                                            {"mid", "\u2223"},       {"lfloor", "\u230A"},
                                            {"rfloor", "\u230B"},    {"lceil", "\u2308"},
                                            {"rceil", "\u2309"},     {"langle", "\u27E8"},
                                            {"rangle", "\u27E9"},    {"ll", "\u226A"},
                                            {"gg", "\u226B"},        {"propto", "\u221D"},
                                            {"lt", "<"},             {"gt", ">"},
                                            {"vee", "\u2228"},       {"wedge", "\u2227"}});

constexpr auto BIG_OPERATORS = std::to_array<Symbol>(
    {{"sum", "\u2211"}, {"prod", "\u220F"}, {"bigcup", "\u22C3"}, {"bigcap", "\u22C2"},
     {"int", "\u222B"}});

constexpr auto FUNCTION_NAMES = std::to_array<std::string_view>({
    "log", "ln",  "lg",  "sin", "cos", "tan",  "cot", "sec", "csc",    "arcsin",
    "arccos", "arctan", "sinh", "cosh", "tanh", "exp", "gcd", "deg", "det", "dim",
    "ker", "lim", "max", "min", "sup", "inf", "Pr", "arg", "lcm"});

constexpr auto LIMIT_FUNCTIONS = std::to_array<std::string_view>({"lim", "max", "min", "sup", "inf", "gcd",
                                                          "Pr"});

constexpr auto STYLE_COMMANDS = std::to_array<std::string_view>({"mathbf", "mathit", "mathbb", "mathcal",
                                                         "mathsf", "mathtt", "boldsymbol", "mathfrak"});

[[nodiscard]] auto variant_for_style(std::string_view command) -> std::string_view {
  if (command == "mathbf" || command == "boldsymbol") {
    return "bold";
  }
  if (command == "mathit") {
    return "italic";
  }
  if (command == "mathbb") {
    return "double-struck";
  }
  if (command == "mathcal") {
    return "script";
  }
  if (command == "mathsf") {
    return "sans-serif";
  }
  if (command == "mathfrak") {
    return "fraktur";
  }
  return "monospace";
}

struct SpaceCommand {
  char symbol;
  std::string_view width;
};

constexpr auto SPACE_SYMBOLS = std::to_array<SpaceCommand>({
    {',', "0.17em"}, {':', "0.22em"}, {';', "0.28em"}, {'!', "-0.17em"}, {' ', "0.28em"}});

[[nodiscard]] auto xml_text(std::string_view text) -> std::string { return escape_html(text); }

[[nodiscard]] auto element(std::string_view tag, std::string_view body) -> std::string {
  std::string out;
  out.reserve(body.size() + tag.size() * 2 + 5);
  out.push_back('<');
  out += tag;
  out.push_back('>');
  out += body;
  out += "</";
  out += tag;
  out.push_back('>');
  return out;
}

[[nodiscard]] auto token_node(std::string_view tag, std::string_view text) -> std::string {
  return element(tag, xml_text(text));
}

[[nodiscard]] auto wrap_nodes(const std::vector<std::string>& nodes) -> std::string {
  if (nodes.size() == 1) {
    return nodes.front();
  }
  std::string body;
  for (const auto& node : nodes) {
    body += node;
  }
  return element("mrow", body);
}

struct Atom {
  std::string node;
  bool has_limits{false};
};

class LatexParser {
 public:
  explicit LatexParser(std::string_view source) : src_(source) {}

  [[nodiscard]] auto parse() -> Result<std::string> {
    auto nodes = parse_sequence(false);
    if (!nodes.has_value()) {
      return std::unexpected(nodes.error());
    }
    std::string body;
    for (const auto& node : *nodes) {
      body += node;
    }
    return body;
  }

 private:
  [[nodiscard]] auto at_end() const noexcept -> bool { return pos_ >= src_.size(); }

  void skip_space() {
    while (!at_end() && is_ascii_space(src_[pos_])) {
      ++pos_;
    }
  }

  [[nodiscard]] auto enter() -> Result<void> {
    if (++depth_ > MAX_HTML_NESTING_DEPTH) {
      return std::unexpected(invalid("latex nesting exceeds the allowed depth"));
    }
    return {};
  }

  [[nodiscard]] auto parse_sequence(bool is_braced) -> Result<std::vector<std::string>> {
    if (auto entered = enter(); !entered.has_value()) {
      return std::unexpected(entered.error());
    }
    std::vector<std::string> nodes;
    while (true) {
      skip_space();
      if (at_end()) {
        if (is_braced) {
          return std::unexpected(invalid("latex has an unclosed brace"));
        }
        break;
      }
      if (src_[pos_] == '}') {
        if (!is_braced) {
          return std::unexpected(invalid("latex has an unmatched closing brace"));
        }
        ++pos_;
        break;
      }
      auto item = parse_item();
      if (!item.has_value()) {
        return std::unexpected(item.error());
      }
      if (!item->empty()) {
        nodes.push_back(std::move(*item));
      }
    }
    --depth_;
    return nodes;
  }

  [[nodiscard]] auto parse_argument() -> Result<std::string> {
    skip_space();
    if (at_end()) {
      return std::unexpected(invalid("latex command is missing an argument"));
    }
    if (src_[pos_] == '{') {
      ++pos_;
      auto nodes = parse_sequence(true);
      if (!nodes.has_value()) {
        return std::unexpected(nodes.error());
      }
      return wrap_nodes(*nodes);
    }
    auto atom = parse_atom();
    if (!atom.has_value()) {
      return std::unexpected(atom.error());
    }
    return std::move(atom->node);
  }

  [[nodiscard]] auto parse_item() -> Result<std::string> {
    auto base = parse_atom();
    if (!base.has_value()) {
      return std::unexpected(base.error());
    }
    std::optional<std::string> sup;
    std::optional<std::string> sub;
    while (true) {
      skip_space();
      if (at_end()) {
        break;
      }
      const char ch = src_[pos_];
      if (ch != '^' && ch != '_' && ch != '\'') {
        break;
      }
      ++pos_;
      auto& slot = ch == '_' ? sub : sup;
      if (slot.has_value()) {
        return std::unexpected(invalid("latex has a repeated script"));
      }
      if (ch == '\'') {
        slot = token_node("mo", "\u2032");
        continue;
      }
      auto argument = parse_argument();
      if (!argument.has_value()) {
        return std::unexpected(argument.error());
      }
      slot = std::move(*argument);
    }
    if (!sup.has_value() && !sub.has_value()) {
      return std::move(base->node);
    }
    const std::string head = base->node.empty() ? element("mrow", "") : base->node;
    if (base->has_limits) {
      if (sup.has_value() && sub.has_value()) {
        return element("munderover", head + *sub + *sup);
      }
      return sup.has_value() ? element("mover", head + *sup) : element("munder", head + *sub);
    }
    if (sup.has_value() && sub.has_value()) {
      return element("msubsup", head + *sub + *sup);
    }
    return sup.has_value() ? element("msup", head + *sup) : element("msub", head + *sub);
  }

  [[nodiscard]] auto parse_atom() -> Result<Atom> {
    skip_space();
    if (at_end()) {
      return std::unexpected(invalid("latex ends where an operand is required"));
    }
    const char ch = src_[pos_];
    if (ch == '{') {
      ++pos_;
      auto nodes = parse_sequence(true);
      if (!nodes.has_value()) {
        return std::unexpected(nodes.error());
      }
      return Atom{wrap_nodes(*nodes), false};
    }
    if (ch == '\\') {
      ++pos_;
      return parse_command();
    }
    if (ch == '^' || ch == '_' || ch == '\'') {
      return Atom{"", false};
    }
    if (is_ascii_digit(ch)) {
      return Atom{parse_number(), false};
    }
    if (is_ascii_alpha(ch)) {
      ++pos_;
      return Atom{token_node("mi", std::string_view{&src_[pos_ - 1], 1}), false};
    }
    if (static_cast<unsigned char>(ch) >= 0x80U) {
      return Atom{parse_unicode_text(), false};
    }
    return parse_symbol_char(ch);
  }

  [[nodiscard]] auto parse_number() -> std::string {
    const std::size_t start = pos_;
    while (!at_end() && is_ascii_digit(src_[pos_])) {
      ++pos_;
    }
    if (pos_ + 1 < src_.size() && src_[pos_] == '.' && is_ascii_digit(src_[pos_ + 1])) {
      ++pos_;
      while (!at_end() && is_ascii_digit(src_[pos_])) {
        ++pos_;
      }
    }
    return token_node("mn", src_.substr(start, pos_ - start));
  }

  [[nodiscard]] auto parse_unicode_text() -> std::string {
    const std::size_t start = pos_;
    ++pos_;
    while (!at_end() && (static_cast<unsigned char>(src_[pos_]) & 0xC0U) == 0x80U) {
      ++pos_;
    }
    return token_node("mtext", src_.substr(start, pos_ - start));
  }

  [[nodiscard]] auto parse_symbol_char(char ch) -> Result<Atom> {
    ++pos_;
    switch (ch) {
      case '-':
        return Atom{token_node("mo", "\u2212"), false};
      case '*':
        return Atom{token_node("mo", "\u2217"), false};
      case '~':
        return Atom{"<mspace width=\"0.28em\"/>", false};
      case '+':
      case '=':
      case '<':
      case '>':
      case '/':
      case ',':
      case ';':
      case ':':
      case '!':
      case '(':
      case ')':
      case '[':
      case ']':
      case '|':
      case '.':
      case '?':
        return Atom{token_node("mo", std::string_view{&ch, 1}), false};
      default:
        return std::unexpected(invalid("latex contains an unsupported character"));
    }
  }

  [[nodiscard]] auto read_command_name() -> std::string {
    const std::size_t start = pos_;
    while (!at_end() && is_ascii_alpha(src_[pos_])) {
      ++pos_;
    }
    if (pos_ == start && !at_end()) {
      ++pos_;
    }
    return std::string{src_.substr(start, pos_ - start)};
  }

  [[nodiscard]] auto read_braced_text() -> Result<std::string> {
    skip_space();
    if (at_end() || src_[pos_] != '{') {
      return std::unexpected(invalid("latex text command requires a braced argument"));
    }
    ++pos_;
    std::size_t depth = 1;
    const std::size_t start = pos_;
    while (!at_end() && depth > 0) {
      if (src_[pos_] == '{') {
        ++depth;
      } else if (src_[pos_] == '}') {
        --depth;
      }
      ++pos_;
    }
    if (depth != 0) {
      return std::unexpected(invalid("latex text argument has an unclosed brace"));
    }
    return std::string{src_.substr(start, pos_ - start - 1)};
  }

  [[nodiscard]] auto parse_two_arguments(std::string_view tag) -> Result<Atom> {
    auto first = parse_argument();
    if (!first.has_value()) {
      return std::unexpected(first.error());
    }
    auto second = parse_argument();
    if (!second.has_value()) {
      return std::unexpected(second.error());
    }
    return Atom{element(tag, *first + *second), false};
  }

  [[nodiscard]] auto parse_sqrt() -> Result<Atom> {
    skip_space();
    if (!at_end() && src_[pos_] == '[') {
      const std::size_t close = src_.find(']', pos_);
      if (close == std::string_view::npos) {
        return std::unexpected(invalid("latex root index has no closing bracket"));
      }
      LatexParser index_parser{src_.substr(pos_ + 1, close - pos_ - 1)};
      index_parser.depth_ = depth_;
      auto index = index_parser.parse();
      if (!index.has_value()) {
        return std::unexpected(index.error());
      }
      pos_ = close + 1;
      auto radicand = parse_argument();
      if (!radicand.has_value()) {
        return std::unexpected(radicand.error());
      }
      return Atom{element("mroot", *radicand + element("mrow", *index)), false};
    }
    auto radicand = parse_argument();
    if (!radicand.has_value()) {
      return std::unexpected(radicand.error());
    }
    return Atom{element("msqrt", *radicand), false};
  }

  [[nodiscard]] auto parse_delimiter(bool is_left) -> Result<Atom> {
    skip_space();
    if (at_end()) {
      return std::unexpected(invalid("latex delimiter is missing"));
    }
    std::string glyph;
    if (src_[pos_] == '\\') {
      ++pos_;
      const std::string name = read_command_name();
      const auto found = std::ranges::find_if(
          OPERATORS, [&](const Symbol& symbol) { return symbol.name == name; });
      if (found != OPERATORS.end()) {
        glyph = std::string{found->glyph};
      } else if (name == "{" || name == "}" || name == "|") {
        glyph = name;
      } else {
        return std::unexpected(invalid("latex delimiter command is unsupported"));
      }
    } else {
      glyph = std::string{src_[pos_]};
      ++pos_;
    }
    if (glyph == ".") {
      return Atom{"", false};
    }
    constexpr std::string_view FENCES = "()[]|";
    if (glyph.size() == 1 && FENCES.find(glyph.front()) == std::string_view::npos &&
        glyph != "{" && glyph != "}") {
      return std::unexpected(invalid("latex delimiter is unsupported"));
    }
    const std::string_view form = is_left ? "prefix" : "postfix";
    return Atom{"<mo fence=\"true\" form=\"" + std::string{form} + "\">" + xml_text(glyph) + "</mo>",
                false};
  }

  [[nodiscard]] auto parse_command() -> Result<Atom> {
    if (at_end()) {
      return std::unexpected(invalid("latex ends with a lone backslash"));
    }
    const std::string name = read_command_name();
    if (name.size() == 1 && !is_ascii_alpha(name.front())) {
      return parse_symbol_command(name.front());
    }
    if (const auto found = std::ranges::find_if(
            GREEK, [&](const Symbol& symbol) { return symbol.name == name; });
        found != GREEK.end()) {
      return Atom{token_node("mi", found->glyph), false};
    }
    if (const auto found = std::ranges::find_if(
            OPERATORS, [&](const Symbol& symbol) { return symbol.name == name; });
        found != OPERATORS.end()) {
      return Atom{token_node("mo", found->glyph), false};
    }
    if (const auto found = std::ranges::find_if(
            BIG_OPERATORS, [&](const Symbol& symbol) { return symbol.name == name; });
        found != BIG_OPERATORS.end()) {
      return Atom{token_node("mo", found->glyph), name != "int"};
    }
    if (contains(FUNCTION_NAMES, name)) {
      return Atom{token_node("mi", name), contains(LIMIT_FUNCTIONS, name)};
    }
    return parse_structured_command(name);
  }

  [[nodiscard]] auto parse_symbol_command(char symbol) -> Result<Atom> {
    for (const auto& space : SPACE_SYMBOLS) {
      if (space.symbol == symbol) {
        return Atom{"<mspace width=\"" + std::string{space.width} + "\"/>", false};
      }
    }
    switch (symbol) {
      case '{':
      case '}':
      case '%':
      case '&':
      case '#':
      case '_':
      case '$':
      case '|':
        return Atom{token_node("mo", std::string_view{&symbol, 1}), false};
      default:
        return std::unexpected(invalid("latex symbol command is unsupported"));
    }
  }

  [[nodiscard]] auto parse_structured_command(const std::string& name) -> Result<Atom> {
    if (name == "frac" || name == "dfrac" || name == "tfrac") {
      return parse_two_arguments("mfrac");
    }
    if (name == "sqrt") {
      return parse_sqrt();
    }
    if (name == "binom") {
      return parse_binomial();
    }
    if (name == "left" || name == "right") {
      return parse_delimiter(name == "left");
    }
    if (name == "overline" || name == "underline") {
      return parse_line_decoration(name == "overline");
    }
    if (name == "text" || name == "textrm" || name == "textbf" || name == "mathrm" ||
        name == "operatorname") {
      auto text = read_braced_text();
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      return Atom{token_node("mtext", *text), false};
    }
    if (contains(STYLE_COMMANDS, name)) {
      auto body = parse_argument();
      if (!body.has_value()) {
        return std::unexpected(body.error());
      }
      return Atom{"<mstyle mathvariant=\"" + std::string{variant_for_style(name)} + "\">" + *body +
                      "</mstyle>",
                  false};
    }
    if (name == "quad" || name == "qquad") {
      return Atom{std::string{name == "quad" ? "<mspace width=\"1em\"/>" : "<mspace width=\"2em\"/>"},
                  false};
    }
    if (name == "bmod") {
      return Atom{token_node("mo", "mod"), false};
    }
    if (name == "pmod") {
      auto modulus = parse_argument();
      if (!modulus.has_value()) {
        return std::unexpected(modulus.error());
      }
      return Atom{element("mrow", "<mspace width=\"1em\"/><mo>(</mo><mi>mod</mi>"
                                  "<mspace width=\"0.28em\"/>" +
                                      *modulus + "<mo>)</mo>"),
                  false};
    }
    return std::unexpected(invalid("latex command is unsupported: \\" + name));
  }

  [[nodiscard]] auto parse_binomial() -> Result<Atom> {
    auto top = parse_argument();
    if (!top.has_value()) {
      return std::unexpected(top.error());
    }
    auto bottom = parse_argument();
    if (!bottom.has_value()) {
      return std::unexpected(bottom.error());
    }
    const std::string rows = element("mtr", element("mtd", *top)) + element("mtr", element("mtd", *bottom));
    return Atom{element("mrow", "<mo>(</mo>" + element("mtable", rows) + "<mo>)</mo>"), false};
  }

  [[nodiscard]] auto parse_line_decoration(bool is_over) -> Result<Atom> {
    auto body = parse_argument();
    if (!body.has_value()) {
      return std::unexpected(body.error());
    }
    const std::string bar = "<mo>\u203E</mo>";
    return Atom{is_over ? element("mover", *body + bar) : element("munder", *body + bar), false};
  }

  std::string_view src_;
  std::size_t pos_{0};
  std::size_t depth_{0};
};

[[nodiscard]] auto split_lines(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start <= text.size()) {
    std::size_t stop = text.find('\n', start);
    if (stop == std::string_view::npos) {
      stop = text.size();
    }
    std::string_view line = text.substr(start, stop - start);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.emplace_back(line);
    start = stop + 1;
  }
  return lines;
}

[[nodiscard]] auto is_blank(std::string_view line) noexcept -> bool {
  return trim_ascii(line).empty();
}

[[nodiscard]] auto leading_spaces(std::string_view line) noexcept -> std::size_t {
  std::size_t count = 0;
  while (count < line.size() && line[count] == ' ') {
    ++count;
  }
  return count;
}

struct Fence {
  char marker{'`'};
  std::size_t length{0};
  std::string info;
};

[[nodiscard]] auto parse_fence(std::string_view line) -> std::optional<Fence> {
  const std::size_t indent = leading_spaces(line);
  if (indent > 3 || indent >= line.size()) {
    return std::nullopt;
  }
  const char marker = line[indent];
  if (marker != '`' && marker != '~') {
    return std::nullopt;
  }
  std::size_t count = 0;
  while (indent + count < line.size() && line[indent + count] == marker) {
    ++count;
  }
  if (count < 3) {
    return std::nullopt;
  }
  return Fence{marker, count, std::string{trim_ascii(line.substr(indent + count))}};
}

[[nodiscard]] auto heading_level(std::string_view line) noexcept -> std::size_t {
  const std::size_t indent = leading_spaces(line);
  if (indent > 3) {
    return 0;
  }
  std::size_t count = 0;
  while (indent + count < line.size() && line[indent + count] == '#') {
    ++count;
  }
  if (count == 0 || count > 6) {
    return 0;
  }
  const std::size_t after = indent + count;
  return (after == line.size() || line[after] == ' ') ? count : 0;
}

[[nodiscard]] auto is_thematic_break(std::string_view line) noexcept -> bool {
  const std::string_view trimmed = trim_ascii(line);
  if (trimmed.size() < 3) {
    return false;
  }
  const char marker = trimmed.front();
  if (marker != '-' && marker != '*' && marker != '_') {
    return false;
  }
  std::size_t count = 0;
  for (const char ch : trimmed) {
    if (ch == marker) {
      ++count;
    } else if (ch != ' ') {
      return false;
    }
  }
  return count >= 3;
}

struct ListMarker {
  bool is_ordered{false};
  std::size_t content_offset{0};
};

[[nodiscard]] auto parse_list_marker(std::string_view line) -> std::optional<ListMarker> {
  const std::size_t indent = leading_spaces(line);
  if (indent > 3 || indent >= line.size()) {
    return std::nullopt;
  }
  const char first = line[indent];
  if ((first == '-' || first == '*' || first == '+') && indent + 1 < line.size() &&
      line[indent + 1] == ' ' && !is_thematic_break(line)) {
    return ListMarker{false, indent + 2};
  }
  std::size_t digits = 0;
  while (indent + digits < line.size() && is_ascii_digit(line[indent + digits])) {
    ++digits;
  }
  const std::size_t after = indent + digits;
  if (digits > 0 && digits <= 9 && after + 1 < line.size() &&
      (line[after] == '.' || line[after] == ')') && line[after + 1] == ' ') {
    return ListMarker{true, after + 2};
  }
  return std::nullopt;
}

[[nodiscard]] auto is_raw_html_start(std::string_view line) noexcept -> bool {
  const std::string_view trimmed = trim_ascii(line);
  return trimmed.size() >= 2 && trimmed.front() == '<' &&
         (is_ascii_alpha(trimmed[1]) || trimmed[1] == '/' || trimmed[1] == '!');
}

[[nodiscard]] auto is_blockquote_line(std::string_view line) noexcept -> bool {
  const std::size_t indent = leading_spaces(line);
  return indent <= 3 && indent < line.size() && line[indent] == '>';
}

[[nodiscard]] auto split_table_cells(std::string_view line) -> std::vector<std::string_view> {
  std::string_view body = trim_ascii(line);
  if (!body.empty() && body.front() == '|') {
    body.remove_prefix(1);
  }
  if (!body.empty() && body.back() == '|') {
    body.remove_suffix(1);
  }
  std::vector<std::string_view> cells;
  std::size_t start = 0;
  while (start <= body.size()) {
    std::size_t stop = start;
    while (stop < body.size() && body[stop] != '|') {
      stop += (body[stop] == '\\' && stop + 1 < body.size()) ? 2 : 1;
    }
    stop = std::min(stop, body.size());
    cells.push_back(trim_ascii(body.substr(start, stop - start)));
    start = stop + 1;
  }
  return cells;
}

[[nodiscard]] auto is_table_separator(std::string_view line) -> bool {
  if (line.find('|') == std::string_view::npos) {
    return false;
  }
  const auto cells = split_table_cells(line);
  if (cells.empty()) {
    return false;
  }
  return std::ranges::all_of(cells, [](std::string_view cell) {
    std::size_t dashes = 0;
    for (std::size_t i = 0; i < cell.size(); ++i) {
      if (cell[i] == '-') {
        ++dashes;
      } else if (!((cell[i] == ':' && (i == 0 || i + 1 == cell.size())))) {
        return false;
      }
    }
    return dashes >= 1;
  });
}

[[nodiscard]] auto is_table_start(const std::vector<std::string>& lines, std::size_t index) -> bool {
  return index + 1 < lines.size() && lines[index].find('|') != std::string::npos &&
         is_table_separator(lines[index + 1]);
}

[[nodiscard]] auto is_block_start(const std::vector<std::string>& lines, std::size_t index) -> bool {
  const std::string& line = lines[index];
  if (parse_fence(line).has_value() || heading_level(line) != 0 || is_thematic_break(line) ||
      is_blockquote_line(line) || is_raw_html_start(line) || is_table_start(lines, index)) {
    return true;
  }
  const auto marker = parse_list_marker(line);
  if (!marker.has_value()) {
    return false;
  }
  return !marker->is_ordered || line.substr(leading_spaces(line)).starts_with("1.");
}

[[nodiscard]] auto find_unescaped(std::string_view text, std::string_view needle, std::size_t from)
    -> std::size_t {
  std::size_t at = from;
  while (at < text.size()) {
    if (text[at] == '\\') {
      at += 2;
      continue;
    }
    if (text.substr(at).starts_with(needle)) {
      return at;
    }
    ++at;
  }
  return std::string_view::npos;
}

[[nodiscard]] auto find_tag_end(std::string_view text, std::size_t pos) -> std::size_t {
  if (text.substr(pos).starts_with("<!--")) {
    const std::size_t close = text.find("-->", pos + 4);
    return close == std::string_view::npos ? close : close + 3;
  }
  char quote = '\0';
  for (std::size_t i = pos + 1; i < text.size(); ++i) {
    const char ch = text[i];
    if (quote != '\0') {
      quote = ch == quote ? '\0' : quote;
    } else if (ch == '"' || ch == '\'') {
      quote = ch;
    } else if (ch == '>') {
      return i + 1;
    }
  }
  return std::string_view::npos;
}

[[nodiscard]] auto is_punctuation(char ch) noexcept -> bool {
  return (ch >= '!' && ch <= '/') || (ch >= ':' && ch <= '@') || (ch >= '[' && ch <= '`') ||
         (ch >= '{' && ch <= '~');
}

[[nodiscard]] auto render_inline(std::string_view text, std::size_t depth) -> Result<std::string>;

[[nodiscard]] auto render_math_span(std::string_view text, std::size_t& i)
    -> std::optional<Result<std::string>> {
  const bool is_display = i + 1 < text.size() && text[i + 1] == '$';
  const std::size_t open_len = is_display ? 2 : 1;
  const std::size_t start = i + open_len;
  const std::size_t close = find_unescaped(text, is_display ? "$$" : "$", start);
  if (close == std::string_view::npos || close == start) {
    return std::nullopt;
  }
  const std::string_view body = text.substr(start, close - start);
  if (!is_display) {
    const bool is_padded = is_ascii_space(body.front()) || is_ascii_space(body.back());
    const bool is_price = close + 1 < text.size() && is_ascii_digit(text[close + 1]);
    if (is_padded || is_price || body.find("\n\n") != std::string_view::npos) {
      return std::nullopt;
    }
  } else if (trim_ascii(body).empty()) {
    return std::nullopt;
  }
  i = close + open_len;
  return latex_to_mathml(body, is_display);
}

[[nodiscard]] auto render_emphasis(std::string_view text, std::size_t& i, std::size_t depth)
    -> std::optional<Result<std::string>> {
  const bool is_strong = i + 1 < text.size() && text[i + 1] == '*';
  const std::size_t open_len = is_strong ? 2 : 1;
  const std::size_t start = i + open_len;
  if (start >= text.size() || is_ascii_space(text[start])) {
    return std::nullopt;
  }
  const std::size_t close = find_unescaped(text, is_strong ? "**" : "*", start);
  if (close == std::string_view::npos || close == start || is_ascii_space(text[close - 1])) {
    return std::nullopt;
  }
  auto inner = render_inline(text.substr(start, close - start), depth + 1);
  i = close + open_len;
  if (!inner.has_value()) {
    return Result<std::string>{std::unexpected(inner.error())};
  }
  return Result<std::string>{element(is_strong ? "strong" : "em", *inner)};
}

[[nodiscard]] auto render_link(std::string_view text, std::size_t& i, std::size_t depth)
    -> std::optional<Result<std::string>> {
  const std::size_t label_end = find_unescaped(text, "]", i + 1);
  if (label_end == std::string_view::npos || label_end + 1 >= text.size() ||
      text[label_end + 1] != '(') {
    return std::nullopt;
  }
  const std::size_t url_end = text.find(')', label_end + 2);
  if (url_end == std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view url = trim_ascii(text.substr(label_end + 2, url_end - label_end - 2));
  const std::size_t space = url.find(' ');
  if (space != std::string_view::npos) {
    url = url.substr(0, space);
  }
  auto label = render_inline(text.substr(i + 1, label_end - i - 1), depth + 1);
  i = url_end + 1;
  if (!label.has_value()) {
    return Result<std::string>{std::unexpected(label.error())};
  }
  return Result<std::string>{"<a href=\"" + escape_html(url) + "\">" + *label + "</a>"};
}

[[nodiscard]] auto render_code_span(std::string_view text, std::size_t& i)
    -> std::optional<std::string> {
  std::size_t run = 0;
  while (i + run < text.size() && text[i + run] == '`') {
    ++run;
  }
  std::size_t at = i + run;
  while (at < text.size()) {
    if (text[at] != '`') {
      ++at;
      continue;
    }
    std::size_t close_run = 0;
    while (at + close_run < text.size() && text[at + close_run] == '`') {
      ++close_run;
    }
    if (close_run == run) {
      std::string_view body = text.substr(i + run, at - i - run);
      if (body.size() >= 2 && body.front() == ' ' && body.back() == ' ' && !is_blank(body)) {
        body = body.substr(1, body.size() - 2);
      }
      i = at + close_run;
      return element("code", escape_html(body));
    }
    at += close_run;
  }
  return std::nullopt;
}

[[nodiscard]] auto render_inline(std::string_view text, std::size_t depth) -> Result<std::string> {
  if (depth > MAX_HTML_NESTING_DEPTH) {
    return std::unexpected(invalid("markdown nesting exceeds the allowed depth"));
  }
  std::string out;
  out.reserve(text.size() + text.size() / 4);
  std::size_t i = 0;
  while (i < text.size()) {
    const char ch = text[i];
    std::optional<Result<std::string>> special;
    if (ch == '\\' && i + 1 < text.size() && is_punctuation(text[i + 1])) {
      append_escaped(out, text.substr(i + 1, 1));
      i += 2;
      continue;
    }
    if (ch == '`') {
      if (auto code = render_code_span(text, i); code.has_value()) {
        out += *code;
        continue;
      }
      while (i < text.size() && text[i] == '`') {
        out.push_back('`');
        ++i;
      }
      continue;
    }
    if (ch == '$') {
      special = render_math_span(text, i);
    } else if (ch == '*') {
      special = render_emphasis(text, i, depth);
    } else if (ch == '[') {
      special = render_link(text, i, depth);
    }
    if (special.has_value()) {
      if (!special->has_value()) {
        return std::unexpected(special->error());
      }
      out += **special;
      continue;
    }
    if (ch == '<') {
      const bool is_tag_like = i + 1 < text.size() &&
                               (is_ascii_alpha(text[i + 1]) || text[i + 1] == '/' ||
                                text[i + 1] == '!');
      const std::size_t end = is_tag_like ? find_tag_end(text, i) : std::string_view::npos;
      if (end != std::string_view::npos) {
        out.append(text.substr(i, end - i));
        i = end;
        continue;
      }
      out += "&lt;";
    } else if (ch == '>') {
      out += "&gt;";
    } else {
      out.push_back(ch);
    }
    ++i;
  }
  return out;
}

[[nodiscard]] auto render_blocks(const std::vector<std::string>& lines, std::size_t depth)
    -> Result<std::vector<std::string>>;

[[nodiscard]] auto join_lines(const std::vector<std::string>& lines, std::size_t from,
                              std::size_t to) -> std::string {
  std::string joined;
  for (std::size_t i = from; i < to; ++i) {
    if (i > from) {
      joined.push_back('\n');
    }
    joined += lines[i];
  }
  return joined;
}

[[nodiscard]] auto render_fence(const std::vector<std::string>& lines, std::size_t& index,
                                const Fence& fence) -> std::string {
  std::string code;
  ++index;
  while (index < lines.size()) {
    const auto closing = parse_fence(lines[index]);
    if (closing.has_value() && closing->marker == fence.marker && closing->length >= fence.length &&
        closing->info.empty()) {
      ++index;
      break;
    }
    code += lines[index];
    code.push_back('\n');
    ++index;
  }
  std::string class_attr;
  std::string_view language = std::string_view{fence.info};
  language = language.substr(0, language.find(' '));
  const bool is_language = !language.empty() && language.size() <= 32 &&
                           std::ranges::all_of(language, [](char ch) {
                             return is_ascii_alpha(ch) || is_ascii_digit(ch) || ch == '+' ||
                                    ch == '-' || ch == '_' || ch == '#';
                           });
  if (is_language) {
    std::string token;
    for (const char ch : language) {
      token.push_back((ch == '+' || ch == '#') ? 'x' : ch);
    }
    class_attr = " class=\"language-" + token + "\"";
  }
  return "<pre><code" + class_attr + ">" + escape_html(code) + "</code></pre>";
}

[[nodiscard]] auto render_list(const std::vector<std::string>& lines, std::size_t& index,
                               std::size_t depth) -> Result<std::string> {
  const bool is_ordered = parse_list_marker(lines[index])->is_ordered;
  std::string items;
  while (index < lines.size()) {
    const auto marker = parse_list_marker(lines[index]);
    if (!marker.has_value() || marker->is_ordered != is_ordered) {
      break;
    }
    std::vector<std::string> content{lines[index].substr(marker->content_offset)};
    ++index;
    while (index < lines.size()) {
      const std::string& next = lines[index];
      if (is_blank(next)) {
        break;
      }
      const std::size_t indent = leading_spaces(next);
      if (indent >= 2) {
        content.push_back(next.substr(std::min(indent, marker->content_offset)));
      } else if (!is_block_start(lines, index) && !parse_list_marker(next).has_value()) {
        content.push_back(next);
      } else {
        break;
      }
      ++index;
    }
    auto blocks = render_blocks(content, depth + 1);
    if (!blocks.has_value()) {
      return std::unexpected(blocks.error());
    }
    std::string body;
    if (blocks->size() == 1 && blocks->front().starts_with("<p>") &&
        blocks->front().ends_with("</p>")) {
      body = blocks->front().substr(3, blocks->front().size() - 7);
    } else {
      for (const auto& block : *blocks) {
        body += block;
      }
    }
    items += element("li", body);
    std::size_t lookahead = index;
    while (lookahead < lines.size() && is_blank(lines[lookahead])) {
      ++lookahead;
    }
    if (lookahead > index && lookahead < lines.size()) {
      const auto upcoming = parse_list_marker(lines[lookahead]);
      if (upcoming.has_value() && upcoming->is_ordered == is_ordered) {
        index = lookahead;
      }
    }
  }
  return element(is_ordered ? "ol" : "ul", items);
}

[[nodiscard]] auto render_table(const std::vector<std::string>& lines, std::size_t& index,
                                std::size_t depth) -> Result<std::string> {
  std::string head_row;
  for (const auto cell : split_table_cells(lines[index])) {
    auto inner = render_inline(cell, depth + 1);
    if (!inner.has_value()) {
      return std::unexpected(inner.error());
    }
    head_row += element("th", *inner);
  }
  index += 2;
  std::string body_rows;
  while (index < lines.size() && !is_blank(lines[index]) &&
         lines[index].find('|') != std::string::npos) {
    std::string row;
    for (const auto cell : split_table_cells(lines[index])) {
      auto inner = render_inline(cell, depth + 1);
      if (!inner.has_value()) {
        return std::unexpected(inner.error());
      }
      row += element("td", *inner);
    }
    body_rows += element("tr", row);
    ++index;
  }
  return element("table", element("thead", element("tr", head_row)) + element("tbody", body_rows));
}

[[nodiscard]] auto render_blocks(const std::vector<std::string>& lines, std::size_t depth)
    -> Result<std::vector<std::string>> {
  if (depth > MAX_HTML_NESTING_DEPTH) {
    return std::unexpected(invalid("markdown nesting exceeds the allowed depth"));
  }
  std::vector<std::string> blocks;
  std::size_t index = 0;
  while (index < lines.size()) {
    const std::string& line = lines[index];
    if (is_blank(line)) {
      ++index;
      continue;
    }
    if (const auto fence = parse_fence(line); fence.has_value()) {
      blocks.push_back(render_fence(lines, index, *fence));
      continue;
    }
    if (const std::size_t level = heading_level(line); level != 0) {
      std::string_view title = trim_ascii(line);
      title.remove_prefix(level);
      auto inner = render_inline(trim_ascii(title), depth + 1);
      if (!inner.has_value()) {
        return std::unexpected(inner.error());
      }
      blocks.push_back(element("h" + std::to_string(level), *inner));
      ++index;
      continue;
    }
    if (is_thematic_break(line)) {
      blocks.emplace_back("<hr>");
      ++index;
      continue;
    }
    if (is_blockquote_line(line)) {
      std::vector<std::string> inner_lines;
      while (index < lines.size() && is_blockquote_line(lines[index])) {
        std::string_view body = lines[index];
        body.remove_prefix(leading_spaces(body) + 1);
        if (!body.empty() && body.front() == ' ') {
          body.remove_prefix(1);
        }
        inner_lines.emplace_back(body);
        ++index;
      }
      auto inner = render_blocks(inner_lines, depth + 1);
      if (!inner.has_value()) {
        return std::unexpected(inner.error());
      }
      std::string body;
      for (const auto& block : *inner) {
        body += block;
      }
      blocks.push_back(element("blockquote", body));
      continue;
    }
    if (is_raw_html_start(line)) {
      const std::size_t start = index;
      while (index < lines.size() && !is_blank(lines[index])) {
        ++index;
      }
      blocks.push_back(join_lines(lines, start, index));
      continue;
    }
    if (is_table_start(lines, index)) {
      auto table = render_table(lines, index, depth);
      if (!table.has_value()) {
        return std::unexpected(table.error());
      }
      blocks.push_back(std::move(*table));
      continue;
    }
    if (parse_list_marker(line).has_value()) {
      auto list = render_list(lines, index, depth);
      if (!list.has_value()) {
        return std::unexpected(list.error());
      }
      blocks.push_back(std::move(*list));
      continue;
    }
    const std::size_t start = index;
    ++index;
    while (index < lines.size() && !is_blank(lines[index]) && !is_block_start(lines, index)) {
      ++index;
    }
    auto inner = render_inline(join_lines(lines, start, index), depth + 1);
    if (!inner.has_value()) {
      return std::unexpected(inner.error());
    }
    blocks.push_back(element("p", *inner));
  }
  return blocks;
}

}  // namespace

auto is_valid_utf8(std::string_view text) noexcept -> bool {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto lead = static_cast<unsigned char>(text[i]);
    std::size_t extra = 0;
    std::uint32_t code_point = 0;
    std::uint32_t minimum = 0;
    if (lead < 0x80U) {
      ++i;
      continue;
    }
    if (lead >= 0xC2U && lead <= 0xDFU) {
      extra = 1;
      code_point = lead & 0x1FU;
      minimum = 0x80U;
    } else if (lead >= 0xE0U && lead <= 0xEFU) {
      extra = 2;
      code_point = lead & 0x0FU;
      minimum = 0x800U;
    } else if (lead >= 0xF0U && lead <= 0xF4U) {
      extra = 3;
      code_point = lead & 0x07U;
      minimum = 0x10000U;
    } else {
      return false;
    }
    if (extra >= text.size() - i) {
      return false;
    }
    for (std::size_t k = 1; k <= extra; ++k) {
      const auto cont = static_cast<unsigned char>(text[i + k]);
      if ((cont & 0xC0U) != 0x80U) {
        return false;
      }
      code_point = (code_point << 6U) | (cont & 0x3FU);
    }
    if (code_point < minimum || code_point > 0x10FFFFU ||
        (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
      return false;
    }
    i += extra + 1;
  }
  return true;
}

auto latex_to_mathml(std::string_view latex, bool is_display) -> Result<std::string> {
  if (latex.size() > MAX_LATEX_BYTES) {
    return std::unexpected(invalid("latex fragment is too long"));
  }
  if (!is_valid_utf8(latex)) {
    return std::unexpected(invalid("latex fragment is not valid UTF-8"));
  }
  LatexParser parser{latex};
  auto body = parser.parse();
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  std::string out = is_display ? "<math display=\"block\">" : "<math display=\"inline\">";
  out += *body;
  out += "</math>";
  return out;
}

auto sanitize_html(std::string_view html) -> Result<std::string> {
  if (html.size() > MAX_STATEMENT_BYTES) {
    return std::unexpected(invalid("statement exceeds the maximum size"));
  }
  if (!is_valid_utf8(html)) {
    return std::unexpected(invalid("statement is not valid UTF-8"));
  }
  return HtmlSanitizer{html}.run();
}

auto render_statement_html(std::string_view markdown) -> Result<std::string> {
  if (markdown.size() > MAX_STATEMENT_BYTES) {
    return std::unexpected(invalid("statement exceeds the maximum size"));
  }
  if (!is_valid_utf8(markdown)) {
    return std::unexpected(invalid("statement is not valid UTF-8"));
  }
  auto blocks = render_blocks(split_lines(markdown), 0);
  if (!blocks.has_value()) {
    return std::unexpected(blocks.error());
  }
  std::string html;
  for (const auto& block : *blocks) {
    html += block;
    html.push_back('\n');
  }
  return sanitize_html(html);
}

}  // namespace cms::bank
