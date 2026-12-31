#include <cms/auth/json_lite.hpp>

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_JSON_BYTES = 1024 * 1024;
constexpr std::size_t MAX_JSON_DEPTH = 32;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto append_utf8(std::string& out, std::uint32_t cp) -> bool {
  if (cp <= 0x7FU) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFU) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0xFFFFU) {
    if (cp >= 0xD800U && cp <= 0xDFFFU) {
      return false;
    }
    out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0x10FFFFU) {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    return false;
  }
  return true;
}

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  auto parse() -> Result<JsonValue> {
    if (text_.size() > MAX_JSON_BYTES) {
      return std::unexpected(invalid("JSON document exceeds size limit"));
    }
    skip_ws();
    auto value = parse_value(0);
    if (!value) {
      return value;
    }
    skip_ws();
    if (pos_ != text_.size()) {
      return std::unexpected(invalid("trailing characters after JSON value"));
    }
    return value;
  }

 private:
  void skip_ws() noexcept {
    while (pos_ < text_.size()) {
      const char ch = text_[pos_];
      if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
        break;
      }
      ++pos_;
    }
  }

  auto parse_value(std::size_t depth) -> Result<JsonValue> {
    if (depth > MAX_JSON_DEPTH) {
      return std::unexpected(invalid("JSON nesting exceeds limit"));
    }
    if (pos_ >= text_.size()) {
      return std::unexpected(invalid("unexpected end of JSON input"));
    }
    const char ch = text_[pos_];
    if (ch == '{') {
      return parse_object(depth);
    }
    if (ch == '[') {
      return parse_array(depth);
    }
    if (ch == '"') {
      auto s = parse_string();
      if (!s) {
        return std::unexpected(s.error());
      }
      JsonValue v;
      v.type = JsonValue::Type::string;
      v.string_value = std::move(*s);
      return v;
    }
    if (ch == 't' || ch == 'f') {
      return parse_bool();
    }
    if (ch == 'n') {
      return parse_null();
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      return parse_number();
    }
    return std::unexpected(invalid("invalid JSON token"));
  }

  auto parse_object(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    JsonValue out;
    out.type = JsonValue::Type::object;
    skip_ws();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return out;
    }
    while (true) {
      skip_ws();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return std::unexpected(invalid("JSON object key must be a string"));
      }
      auto key = parse_string();
      if (!key) {
        return std::unexpected(key.error());
      }
      skip_ws();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return std::unexpected(invalid("JSON object missing colon"));
      }
      ++pos_;
      skip_ws();
      auto value = parse_value(depth + 1);
      if (!value) {
        return value;
      }
      if (!out.object_value.emplace(std::move(*key), std::move(*value)).second) {
        return std::unexpected(invalid("duplicate JSON object key"));
      }
      skip_ws();
      if (pos_ >= text_.size()) {
        return std::unexpected(invalid("unterminated JSON object"));
      }
      if (text_[pos_] == '}') {
        ++pos_;
        return out;
      }
      if (text_[pos_] != ',') {
        return std::unexpected(invalid("JSON object missing comma"));
      }
      ++pos_;
    }
  }

  auto parse_array(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    JsonValue out;
    out.type = JsonValue::Type::array;
    skip_ws();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return out;
    }
    while (true) {
      skip_ws();
      auto value = parse_value(depth + 1);
      if (!value) {
        return value;
      }
      out.array_value.push_back(std::move(*value));
      skip_ws();
      if (pos_ >= text_.size()) {
        return std::unexpected(invalid("unterminated JSON array"));
      }
      if (text_[pos_] == ']') {
        ++pos_;
        return out;
      }
      if (text_[pos_] != ',') {
        return std::unexpected(invalid("JSON array missing comma"));
      }
      ++pos_;
    }
  }

  auto parse_hex4(std::uint32_t& out) -> bool {
    if (pos_ + 4 > text_.size()) {
      return false;
    }
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = text_[pos_ + static_cast<std::size_t>(i)];
      value <<= 4U;
      if (ch >= '0' && ch <= '9') {
        value |= static_cast<std::uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        value |= static_cast<std::uint32_t>(ch - 'a' + 10);
      } else if (ch >= 'A' && ch <= 'F') {
        value |= static_cast<std::uint32_t>(ch - 'A' + 10);
      } else {
        return false;
      }
    }
    pos_ += 4;
    out = value;
    return true;
  }

  auto parse_string() -> Result<std::string> {
    ++pos_;
    std::string out;
    while (pos_ < text_.size()) {
      const auto uch = static_cast<unsigned char>(text_[pos_]);
      if (uch < 0x20U) {
        return std::unexpected(invalid("unescaped control character in JSON string"));
      }
      if (text_[pos_] == '"') {
        ++pos_;
        return out;
      }
      if (text_[pos_] != '\\') {
        out.push_back(text_[pos_]);
        ++pos_;
        continue;
      }
      ++pos_;
      if (pos_ >= text_.size()) {
        return std::unexpected(invalid("unterminated JSON escape"));
      }
      const char esc = text_[pos_++];
      if (esc == '"' || esc == '\\' || esc == '/') {
        out.push_back(esc);
      } else if (esc == 'b') {
        out.push_back('\b');
      } else if (esc == 'f') {
        out.push_back('\f');
      } else if (esc == 'n') {
        out.push_back('\n');
      } else if (esc == 'r') {
        out.push_back('\r');
      } else if (esc == 't') {
        out.push_back('\t');
      } else if (esc == 'u') {
        std::uint32_t cp = 0;
        if (!parse_hex4(cp)) {
          return std::unexpected(invalid("invalid JSON unicode escape"));
        }
        if (cp >= 0xD800U && cp <= 0xDBFFU) {
          if (pos_ + 1 >= text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
            return std::unexpected(invalid("lone JSON high surrogate"));
          }
          pos_ += 2;
          std::uint32_t low = 0;
          if (!parse_hex4(low) || low < 0xDC00U || low > 0xDFFFU) {
            return std::unexpected(invalid("invalid JSON low surrogate"));
          }
          cp = 0x10000U + ((cp - 0xD800U) << 10U) + (low - 0xDC00U);
        }
        if (!append_utf8(out, cp)) {
          return std::unexpected(invalid("invalid JSON unicode code point"));
        }
      } else {
        return std::unexpected(invalid("unknown JSON escape sequence"));
      }
    }
    return std::unexpected(invalid("unterminated JSON string"));
  }

  auto parse_bool() -> Result<JsonValue> {
    JsonValue v;
    v.type = JsonValue::Type::boolean;
    if (text_.substr(pos_, 4) == "true") {
      v.boolean_value = true;
      pos_ += 4;
      return v;
    }
    if (text_.substr(pos_, 5) == "false") {
      v.boolean_value = false;
      pos_ += 5;
      return v;
    }
    return std::unexpected(invalid("invalid JSON boolean"));
  }

  auto parse_null() -> Result<JsonValue> {
    if (text_.substr(pos_, 4) != "null") {
      return std::unexpected(invalid("invalid JSON literal"));
    }
    pos_ += 4;
    JsonValue v;
    v.type = JsonValue::Type::null_value;
    return v;
  }

  auto parse_number() -> Result<JsonValue> {
    const std::size_t start = pos_;
    if (text_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
      return std::unexpected(invalid("invalid JSON number"));
    }
    if (text_[pos_] == '0') {
      ++pos_;
      if (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        return std::unexpected(invalid("JSON number has leading zero"));
      }
    } else {
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    bool is_float = false;
    if (pos_ < text_.size() && text_[pos_] == '.') {
      is_float = true;
      ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return std::unexpected(invalid("invalid JSON fraction"));
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      is_float = true;
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return std::unexpected(invalid("invalid JSON exponent"));
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    const std::string_view slice = text_.substr(start, pos_ - start);
    JsonValue v;
    if (!is_float) {
      std::int64_t value = 0;
      const auto [ptr, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), value);
      if (ec == std::errc() && ptr == slice.data() + slice.size()) {
        v.type = JsonValue::Type::integer;
        v.integer_value = value;
        return v;
      }
    }
    std::string copy(slice);
    char* end = nullptr;
    const double d = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || !std::isfinite(d)) {
      return std::unexpected(invalid("invalid JSON number value"));
    }
    v.type = JsonValue::Type::number;
    v.number_value = d;
    return v;
  }

  std::string_view text_;
  std::size_t pos_{0};
};

}  // namespace

auto JsonValue::find(std::string_view key) const noexcept -> const JsonValue* {
  if (type != Type::object) {
    return nullptr;
  }
  const auto it = object_value.find(key);
  return it == object_value.end() ? nullptr : &it->second;
}

auto JsonValue::string_at(std::string_view key) const -> Result<std::string> {
  const auto* value = find(key);
  if (value == nullptr || value->type != Type::string) {
    return std::unexpected(invalid("missing required JSON string field"));
  }
  return value->string_value;
}

auto JsonValue::int_at(std::string_view key) const -> Result<std::int64_t> {
  const auto* value = find(key);
  if (value == nullptr || value->type != Type::integer) {
    return std::unexpected(invalid("missing required JSON integer field"));
  }
  return value->integer_value;
}

auto JsonValue::bool_at(std::string_view key) const -> Result<bool> {
  const auto* value = find(key);
  if (value == nullptr || value->type != Type::boolean) {
    return std::unexpected(invalid("missing required JSON boolean field"));
  }
  return value->boolean_value;
}

auto parse_json(std::string_view text) -> Result<JsonValue> {
  Parser parser(text);
  return parser.parse();
}

auto json_escape(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size() + 8);
  for (const char ch : text) {
    const std::uint32_t uch = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (uch < 0x20U) {
          constexpr char HEX[] = "0123456789abcdef";
          out.append("\\u00");
          out.push_back(HEX[(uch >> 4U) & 0x0FU]);
          out.push_back(HEX[uch & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  return out;
}

}  // namespace cms::auth
