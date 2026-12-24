#include <cms/gateway/html.hpp>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cms::gateway::html {
namespace {

constexpr std::size_t MAX_FRAGMENT_BYTES = 262144;
constexpr std::string_view URL_ATTRIBUTES[] = {"href", "src", "action", "formaction", "poster",
                                               "cite"};
constexpr std::string_view FORBIDDEN_ELEMENT_TAGS[] = {
    "script", "style", "iframe", "object", "embed", "base",
    "template", "noscript", "frame", "applet", "marquee"};
constexpr std::string_view HTML_TAGS[] = {
    "p",      "br",      "strong", "em",     "b",      "i",      "u",   "s",
    "code",   "pre",     "ul",     "ol",     "li",     "h1",     "h2",  "h3",
    "h4",     "h5",      "h6",     "blockquote", "a",  "span",   "div", "sub",
    "sup",    "hr",      "table",  "thead",  "tbody",  "tr",     "th",  "td",
    "dl",     "dt",      "dd",     "kbd",    "samp",   "var",    "abbr","cite",
    "q",      "del",     "ins",    "section"};
constexpr std::string_view MATH_TAGS[] = {
    "math",     "mrow",     "mi",       "mn",       "mo",       "mtext",  "ms",
    "mspace",   "mfrac",    "msqrt",    "mroot",    "merror",   "mpadded","mphantom",
    "mfenced",  "menclose", "msub",     "msup",     "msubsup",  "munder", "mover",
    "munderover", "mmultiscripts", "mprescripts", "none", "mtable", "mtr", "mtd",
    "mlabeledtr", "semantics", "annotation", "mstyle"};

bool contains(std::string_view haystack, std::string_view needle) {
  return std::string_view::npos != haystack.find(needle);
}

bool is_listed(std::string_view value, const auto& list) {
  return std::any_of(std::begin(list), std::end(list),
                     [value](std::string_view entry) { return entry == value; });
}

char ascii_lower(char character) {
  if (character >= 'A' && character <= 'Z') {
    return static_cast<char>(character - 'A' + 'a');
  }
  return character;
}

std::string lower(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (const char character : text) {
    result.push_back(ascii_lower(character));
  }
  return result;
}

bool is_space(char character) {
  return character == ' ' || character == '\t' || character == '\n' || character == '\r' ||
         character == '\f';
}

bool is_valid_tag_name(std::string_view tag) {
  if (tag.empty() || tag.size() > 32) {
    return false;
  }
  const char first = tag.front();
  if (!(first >= 'a' && first <= 'z')) {
    return false;
  }
  return std::all_of(tag.begin(), tag.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= '0' && character <= '9') || character == '-';
  });
}

bool is_valid_attribute_name(std::string_view name) {
  if (name.empty() || name.size() > 64) {
    return false;
  }
  const char first = name.front();
  if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_' ||
        first == ':')) {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '_' || character == '-' ||
           character == '.' || character == ':';
  });
}

bool is_forbidden_attribute(std::string_view name) {
  const std::string normalized = lower(name);
  if (normalized == "style" || normalized == "srcdoc") {
    return true;
  }
  return normalized.size() > 2 && normalized[0] == 'o' && normalized[1] == 'n';
}

void append_utf8(std::string& out, std::uint32_t code_point) {
  if (code_point <= 0x7fU) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point <= 0x7ffU) {
    out.push_back(static_cast<char>(0xc0U | (code_point >> 6U)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3fU)));
  } else if (code_point <= 0xffffU) {
    out.push_back(static_cast<char>(0xe0U | (code_point >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3fU)));
  } else {
    out.push_back(static_cast<char>(0xf0U | (code_point >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3fU)));
  }
}

int hex_value(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  return -1;
}

std::string decode_entities(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  std::size_t index = 0;
  while (index < text.size()) {
    if (text[index] != '&') {
      out.push_back(text[index++]);
      continue;
    }
    std::size_t cursor = index + 1;
    if (cursor < text.size() && text[cursor] == '#') {
      ++cursor;
      const bool is_hex = cursor < text.size() &&
                          (text[cursor] == 'x' || text[cursor] == 'X');
      if (is_hex) {
        ++cursor;
      }
      const std::size_t digits_start = cursor;
      const std::uint32_t base = is_hex ? 16U : 10U;
      std::uint32_t value = 0;
      bool overflow = false;
      while (cursor < text.size()) {
        const int checked = is_hex ? hex_value(text[cursor])
                                   : (text[cursor] >= '0' && text[cursor] <= '9'
                                          ? text[cursor] - '0'
                                          : -1);
        if (checked < 0) {
          break;
        }
        ++cursor;
        if (!overflow) {
          if (value > 0x10ffffU / base) {
            overflow = true;
          } else {
            value = value * base + static_cast<std::uint32_t>(checked);
            if (value > 0x10ffffU) {
              overflow = true;
            }
          }
        }
      }
      if (cursor > digits_start) {
        if (cursor < text.size() && text[cursor] == ';') {
          ++cursor;
        }
        if (overflow || value == 0 || value > 0x10ffffU ||
            (value >= 0xd800U && value <= 0xdfffU)) {
          append_utf8(out, 0xfffdU);
        } else {
          append_utf8(out, value);
        }
        index = cursor;
        continue;
      }
      out.push_back(text[index++]);
      continue;
    }
    const std::size_t name_start = cursor;
    while (cursor < text.size() && cursor - name_start < 32 &&
           ((text[cursor] >= 'a' && text[cursor] <= 'z') ||
            (text[cursor] >= 'A' && text[cursor] <= 'Z') ||
            (text[cursor] >= '0' && text[cursor] <= '9'))) {
      ++cursor;
    }
    if (cursor > name_start) {
      const std::string name = lower(text.substr(name_start, cursor - name_start));
      char replacement = '\0';
      if (name == "colon") {
        replacement = ':';
      } else if (name == "tab") {
        replacement = '\t';
      } else if (name == "newline") {
        replacement = '\n';
      } else if (name == "sol") {
        replacement = '/';
      } else if (name == "bsol") {
        replacement = '\\';
      } else if (name == "amp") {
        replacement = '&';
      } else if (name == "lt") {
        replacement = '<';
      } else if (name == "gt") {
        replacement = '>';
      } else if (name == "quot") {
        replacement = '"';
      } else if (name == "apos") {
        replacement = '\'';
      } else if (name == "nbsp") {
        replacement = ' ';
      } else if (name == "lpar") {
        replacement = '(';
      } else if (name == "rpar") {
        replacement = ')';
      } else if (name == "semi") {
        replacement = ';';
      }
      const bool has_semicolon = cursor < text.size() && text[cursor] == ';';
      const bool is_legacy = name == "amp" || name == "lt" || name == "gt" ||
                             name == "quot" || name == "nbsp";
      if (replacement != '\0' && (has_semicolon || is_legacy)) {
        out.push_back(replacement);
        index = has_semicolon ? cursor + 1 : cursor;
        continue;
      }
    }
    out.push_back(text[index++]);
  }
  return out;
}

bool is_safe_url(std::string_view value) {
  if (value.empty() || value.size() > 4096) {
    return false;
  }
  const std::string_view raw = value;
  const std::size_t raw_delimiter = raw.find_first_of("/?#");
  const std::string_view raw_scheme_candidate =
      raw_delimiter == std::string_view::npos ? raw : raw.substr(0, raw_delimiter);
  if (contains(raw_scheme_candidate, "&")) {
    return false;
  }
  const std::string decoded = decode_entities(decode_entities(value));
  if (decoded.empty()) {
    return false;
  }
  for (const char character : decoded) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7fU || character == '<' || character == '>' ||
        character == '"' || character == '\'' || character == '`') {
      return false;
    }
  }
  if (contains(decoded, "\\")) {
    return false;
  }
  if (decoded.size() > 1 && decoded[0] == '/' && decoded[1] == '/') {
    return false;
  }
  if (decoded.front() == '/' || decoded.front() == '#' || decoded.front() == '?') {
    return true;
  }
  const std::size_t colon = decoded.find(':');
  const std::size_t delimiter = decoded.find_first_of("/?#");
  if (colon == std::string::npos || (delimiter != std::string::npos && delimiter < colon)) {
    return true;
  }
  const std::string scheme = lower(decoded.substr(0, colon));
  if (scheme.empty() || scheme.front() < 'a' || scheme.front() > 'z') {
    return false;
  }
  for (const char character : scheme) {
    const bool valid = (character >= 'a' && character <= 'z') ||
                       (character >= '0' && character <= '9') || character == '+' ||
                       character == '-' || character == '.';
    if (!valid) {
      return false;
    }
  }
  return scheme == "http" || scheme == "https" || scheme == "mailto";
}

bool is_void_tag(std::string_view tag) {
  constexpr std::string_view VOID_TAGS[] = {"area", "base", "br",  "col",   "embed", "hr",
                                            "img",  "input","link","meta",  "source","track",
                                            "wbr"};
  return is_listed(tag, VOID_TAGS);
}

void append_attribute(std::string& out, const Attribute& attribute, bool allow_url) {
  if (!is_valid_attribute_name(attribute.name)) {
    throw std::invalid_argument("invalid attribute name");
  }
  if (is_forbidden_attribute(attribute.name)) {
    throw std::invalid_argument("forbidden attribute name");
  }
  out.push_back(' ');
  out += attribute.name;
  if (!attribute.value.has_value()) {
    return;
  }
  if (allow_url && is_listed(lower(attribute.name), URL_ATTRIBUTES)) {
    if (!is_safe_url(*attribute.value)) {
      throw std::invalid_argument("unsafe URL attribute value");
    }
  }
  out += "=\"";
  out += escape_html(*attribute.value);
  out.push_back('"');
}

void append_tag(std::string& out, std::string_view tag, const std::vector<Attribute>& attributes,
                bool allow_url) {
  if (!is_valid_tag_name(tag)) {
    throw std::invalid_argument("invalid tag name");
  }
  if (is_listed(tag, FORBIDDEN_ELEMENT_TAGS)) {
    throw std::invalid_argument("forbidden tag name");
  }
  out.push_back('<');
  out += tag;
  for (const Attribute& attribute : attributes) {
    append_attribute(out, attribute, allow_url);
  }
  out.push_back('>');
}

bool is_allowed_sanitized_tag(SanitizedSource source, std::string_view tag) {
  const bool math_ok = is_listed(tag, MATH_TAGS);
  if (source == SanitizedSource::mathml) {
    return math_ok;
  }
  return math_ok || is_listed(tag, HTML_TAGS);
}

bool is_math_length(std::string_view value) {
  if (value.empty() || value.size() > 12) {
    return false;
  }
  std::size_t index = 0;
  if (value[index] == '-') {
    ++index;
  }
  bool has_digit = false;
  while (index < value.size() &&
         ((value[index] >= '0' && value[index] <= '9') || value[index] == '.')) {
    has_digit = has_digit || (value[index] >= '0' && value[index] <= '9');
    ++index;
  }
  if (!has_digit) {
    return false;
  }
  const std::string_view unit = value.substr(index);
  return unit.empty() || unit == "em" || unit == "ex" || unit == "px" || unit == "pt" ||
         unit == "rem";
}

bool is_boolean_word(std::string_view value) { return value == "true" || value == "false"; }

bool is_math_variant(std::string_view value) {
  constexpr std::string_view VARIANTS[] = {
      "normal",       "bold",         "italic",          "bold-italic",
      "double-struck","script",       "bold-script",     "fraktur",
      "bold-fraktur", "sans-serif",   "bold-sans-serif", "sans-serif-italic",
      "monospace"};
  return is_listed(value, VARIANTS);
}

bool is_small_integer(std::string_view value) {
  if (value.empty() || value.size() > 3) {
    return false;
  }
  return std::all_of(value.begin(), value.end(),
                     [](char character) { return character >= '0' && character <= '9'; });
}

bool is_token_list(std::string_view value) {
  if (value.empty() || value.size() > 64) {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '-' || character == '_' ||
           character == ' ';
  });
}

bool is_language_tag(std::string_view value) {
  if (value.empty() || value.size() > 32) {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '-';
  });
}

bool is_allowed_sanitized_attribute(SanitizedSource source, std::string_view tag,
                                    std::string_view name, std::string_view value) {
  static_cast<void>(source);
  const std::string normalized = lower(name);
  if (is_forbidden_attribute(normalized)) {
    return false;
  }
  if (normalized == "href") {
    return tag == "a" && is_safe_url(value);
  }
  if (normalized == "rel") {
    return tag == "a" && is_token_list(value);
  }
  if (normalized == "title") {
    return tag == "a" && value.size() <= 512;
  }
  if (normalized == "lang") {
    return is_language_tag(value);
  }
  if (normalized == "class") {
    return (tag == "pre" || tag == "code" || tag == "span") && is_token_list(value);
  }
  if ((tag == "td" || tag == "th" || tag == "mtd") &&
      (normalized == "colspan" || normalized == "rowspan" || normalized == "columnspan")) {
    return is_small_integer(value);
  }
  if (normalized == "display") {
    return tag == "math" && (value == "inline" || value == "block");
  }
  if (normalized == "mathvariant") {
    return (tag == "mi" || tag == "mn" || tag == "mo" || tag == "mtext" ||
            tag == "mstyle") &&
           is_math_variant(value);
  }
  if (normalized == "displaystyle") {
    return tag == "mstyle" && is_boolean_word(value);
  }
  if (tag == "mo" &&
      (normalized == "stretchy" || normalized == "fence" || normalized == "separator" ||
       normalized == "symmetric" || normalized == "largeop" ||
       normalized == "movablelimits")) {
    return is_boolean_word(value);
  }
  if (tag == "mo" && normalized == "form") {
    return value == "prefix" || value == "infix" || value == "postfix";
  }
  if (tag == "mspace" &&
      (normalized == "width" || normalized == "height" || normalized == "depth")) {
    return is_math_length(value);
  }
  if ((tag == "mover" || tag == "munderover") && normalized == "accent") {
    return is_boolean_word(value);
  }
  if ((tag == "munder" || tag == "munderover") && normalized == "accentunder") {
    return is_boolean_word(value);
  }
  return false;
}

bool is_void_sanitized_tag(std::string_view tag) {
  return tag == "br" || tag == "hr";
}

std::size_t find_tag_close(std::string_view fragment, std::size_t start) {
  char quote = '\0';
  for (std::size_t cursor = start + 1; cursor < fragment.size(); ++cursor) {
    const char character = fragment[cursor];
    if (quote != '\0') {
      if (character == quote) {
        quote = '\0';
      }
      continue;
    }
    if (character == '"' || character == '\'') {
      quote = character;
      continue;
    }
    if (character == '>') {
      return cursor;
    }
  }
  return std::string_view::npos;
}

bool validate_sanitized(SanitizedSource source, std::string_view fragment) {
  if (fragment.size() > MAX_FRAGMENT_BYTES) {
    return false;
  }
  if (contains(fragment, std::string_view("\0", 1))) {
    return false;
  }
  std::size_t index = 0;
  std::vector<std::string> stack;
  while (index < fragment.size()) {
    if (fragment[index] != '<') {
      ++index;
      continue;
    }
    const std::size_t close = find_tag_close(fragment, index);
    if (close == std::string_view::npos) {
      return false;
    }
    const std::string_view tag_body = fragment.substr(index + 1, close - index - 1);
    if (tag_body.empty()) {
      return false;
    }
    bool is_closing = false;
    std::size_t cursor = 0;
    if (tag_body.front() == '/') {
      is_closing = true;
      cursor = 1;
    }
    while (cursor < tag_body.size() && is_space(tag_body[cursor])) {
      ++cursor;
    }
    const std::size_t name_start = cursor;
    while (cursor < tag_body.size() &&
           (std::isalnum(static_cast<unsigned char>(tag_body[cursor])) != 0 ||
            tag_body[cursor] == '-')) {
      ++cursor;
    }
    if (cursor == name_start) {
      return false;
    }
    const std::string tag_name = lower(tag_body.substr(name_start, cursor - name_start));
    if (!is_allowed_sanitized_tag(source, tag_name)) {
      return false;
    }
    if (is_closing) {
      while (cursor < tag_body.size() && is_space(tag_body[cursor])) {
        ++cursor;
      }
      if (cursor != tag_body.size()) {
        return false;
      }
      if (stack.empty() || stack.back() != tag_name) {
        return false;
      }
      stack.pop_back();
      index = close + 1;
      continue;
    }
    bool self_closing = false;
    bool saw_space = false;
    while (cursor < tag_body.size()) {
      const char current = tag_body[cursor];
      if (is_space(current)) {
        saw_space = true;
        ++cursor;
        continue;
      }
      if (current == '/') {
        for (std::size_t position = cursor + 1; position < tag_body.size(); ++position) {
          if (!is_space(tag_body[position])) {
            return false;
          }
        }
        if (!is_void_sanitized_tag(tag_name) && !is_listed(tag_name, MATH_TAGS)) {
          return false;
        }
        self_closing = true;
        break;
      }
      if (!saw_space) {
        return false;
      }
      saw_space = false;
      const std::size_t attr_start = cursor;
      while (cursor < tag_body.size() &&
             (std::isalnum(static_cast<unsigned char>(tag_body[cursor])) != 0 ||
              tag_body[cursor] == '-' || tag_body[cursor] == '_' ||
              tag_body[cursor] == ':')) {
        ++cursor;
      }
      if (cursor == attr_start) {
        return false;
      }
      const std::string attr_name = lower(tag_body.substr(attr_start, cursor - attr_start));
      while (cursor < tag_body.size() && is_space(tag_body[cursor])) {
        ++cursor;
      }
      std::string attr_value;
      if (cursor < tag_body.size() && tag_body[cursor] == '=') {
        ++cursor;
        while (cursor < tag_body.size() && is_space(tag_body[cursor])) {
          ++cursor;
        }
        if (cursor >= tag_body.size()) {
          return false;
        }
        const char quote = tag_body[cursor];
        if (quote != '"' && quote != '\'') {
          return false;
        }
        ++cursor;
        const std::size_t end = tag_body.find(quote, cursor);
        if (end == std::string_view::npos) {
          return false;
        }
        attr_value = std::string(tag_body.substr(cursor, end - cursor));
        cursor = end + 1;
      }
      if (!is_allowed_sanitized_attribute(source, tag_name, attr_name, attr_value)) {
        return false;
      }
    }
    if (!self_closing && !is_void_sanitized_tag(tag_name)) {
      stack.push_back(tag_name);
    }
    index = close + 1;
  }
  return stack.empty();
}

}  // namespace

std::string escape_html(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char character : text) {
    switch (character) {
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
      case '\'':
        out += "&#39;";
        break;
      default:
        out.push_back(character);
        break;
    }
  }
  return out;
}

Html::Html(std::string_view text) : value_(escape_html(text)) {}

Html::Html(const TrustedHtml& trusted) : value_(trusted.fragment()) {}

Html& Html::operator+=(const Html& other) {
  value_ += other.value_;
  return *this;
}

void Html::append(std::string_view text) { value_ += escape_html(text); }

std::optional<TrustedHtml> TrustedHtml::from_sanitized(SanitizedSource source,
                                                       std::string_view fragment) {
  if (!validate_sanitized(source, fragment)) {
    return std::nullopt;
  }
  return TrustedHtml(std::string(fragment));
}

Attribute attr(std::string name, std::string value) {
  return Attribute{std::move(name), std::move(value)};
}

Attribute boolean_attr(std::string name) { return Attribute{std::move(name), std::nullopt}; }

Html element(std::string_view tag, const std::vector<Attribute>& attributes,
             const std::vector<Html>& children) {
  std::string raw;
  append_tag(raw, tag, attributes, true);
  if (is_void_tag(tag)) {
    return Html(std::move(raw), Html::RawTag{});
  }
  for (const Html& child : children) {
    raw += child.str();
  }
  raw += "</";
  raw += tag;
  raw.push_back('>');
  return Html(std::move(raw), Html::RawTag{});
}

Html void_element(std::string_view tag, const std::vector<Attribute>& attributes) {
  std::string raw;
  append_tag(raw, tag, attributes, true);
  return Html(std::move(raw), Html::RawTag{});
}

Html script_ref(std::string_view source) {
  if (source.empty() || source.front() != '/' || source.rfind("//", 0) == 0 ||
      source.find("..") != std::string_view::npos ||
      source.find('"') != std::string_view::npos ||
      source.find('\'') != std::string_view::npos ||
      source.find('<') != std::string_view::npos ||
      source.find('>') != std::string_view::npos ||
      source.find('\\') != std::string_view::npos) {
    throw std::invalid_argument("script source must be a same-origin path");
  }
  for (const char character : source) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7fU) {
      throw std::invalid_argument("script source must be a same-origin path");
    }
  }
  std::string raw = "<script src=\"";
  raw += escape_html(source);
  raw += "\" defer></script>";
  return Html(std::move(raw), Html::RawTag{});
}

Html document_type() { return Html("<!doctype html>", Html::RawTag{}); }

}  // namespace cms::gateway::html
