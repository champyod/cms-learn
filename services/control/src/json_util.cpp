#include "json_util.hpp"

#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include <sodium.h>

namespace cms::control::detail {
namespace {

constexpr std::size_t MAX_JSON_DEPTH = 32;
constexpr std::size_t MAX_JSON_BYTES = 2U * 1024U * 1024U;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto parse_hex4(std::string_view text) -> Result<std::uint32_t> {
  if (text.size() != 4) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated unicode escape"));
  }
  std::uint32_t value = 0;
  for (const char ch : text) {
    value <<= 4U;
    if (ch >= '0' && ch <= '9') {
      value |= static_cast<std::uint32_t>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      value |= static_cast<std::uint32_t>(10 + (ch - 'a'));
    } else if (ch >= 'A' && ch <= 'F') {
      value |= static_cast<std::uint32_t>(10 + (ch - 'A'));
    } else {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid hex digit in unicode escape"));
    }
  }
  return value;
}

auto is_valid_utf8(std::string_view text) noexcept -> bool {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto b0 = static_cast<unsigned char>(text[i]);
    if (b0 <= 0x7FU) {
      ++i;
      continue;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
      if (i + 1 >= text.size()) {
        return false;
      }
      const auto b1 = static_cast<unsigned char>(text[i + 1]);
      if ((b1 & 0xC0U) != 0x80U) {
        return false;
      }
      i += 2;
      continue;
    }
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
      if (i + 2 >= text.size()) {
        return false;
      }
      const auto b1 = static_cast<unsigned char>(text[i + 1]);
      const auto b2 = static_cast<unsigned char>(text[i + 2]);
      if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
        return false;
      }
      if (b0 == 0xE0U && b1 < 0xA0U) {
        return false;
      }
      if (b0 == 0xEDU && b1 >= 0xA0U) {
        return false;
      }
      i += 3;
      continue;
    }
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
      if (i + 3 >= text.size()) {
        return false;
      }
      const auto b1 = static_cast<unsigned char>(text[i + 1]);
      const auto b2 = static_cast<unsigned char>(text[i + 2]);
      const auto b3 = static_cast<unsigned char>(text[i + 3]);
      if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) {
        return false;
      }
      if (b0 == 0xF0U && b1 < 0x90U) {
        return false;
      }
      if (b0 == 0xF4U && b1 >= 0x90U) {
        return false;
      }
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

void append_utf8(std::string& out, std::uint32_t cp) {
  if (cp <= 0x7FU) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFU) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0xFFFFU) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  }
}

class Parser {
 public:
  explicit Parser(std::string_view input) noexcept : input_(input) {}

  [[nodiscard]] auto parse_root() -> Result<JsonValue> {
    skip_ws();
    auto val = parse_value(0);
    if (!val.has_value()) {
      return std::unexpected(val.error());
    }
    skip_ws();
    if (pos_ != input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "trailing characters after JSON value"));
    }
    return val;
  }

 private:
  void skip_ws() noexcept {
    while (pos_ < input_.size()) {
      const char ch = input_[pos_];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  [[nodiscard]] auto parse_value(std::size_t depth) -> Result<JsonValue> {
    if (depth > MAX_JSON_DEPTH) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "JSON nesting exceeds maximum depth"));
    }
    if (pos_ >= input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "unexpected end of JSON input"));
    }
    const char ch = input_[pos_];
    if (ch == '{') {
      return parse_object(depth + 1);
    }
    if (ch == '[') {
      return parse_array(depth + 1);
    }
    if (ch == '"') {
      auto str = parse_string();
      if (!str.has_value()) {
        return std::unexpected(str.error());
      }
      return JsonValue{std::move(*str)};
    }
    if (ch == 't') {
      return parse_literal("true", JsonValue{true});
    }
    if (ch == 'f') {
      return parse_literal("false", JsonValue{false});
    }
    if (ch == 'n') {
      return parse_literal("null", JsonValue{nullptr});
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      return parse_number();
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unexpected token in JSON"));
  }

  [[nodiscard]] auto parse_literal(std::string_view lit, JsonValue out) -> Result<JsonValue> {
    if (input_.substr(pos_, lit.size()) != lit) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid JSON literal"));
    }
    pos_ += lit.size();
    return out;
  }

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON string"));
    }
    ++pos_;
    std::string out;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      const auto byte = static_cast<unsigned char>(ch);
      if (ch == '"') {
        if (!is_valid_utf8(out)) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "invalid UTF-8 sequence in JSON string"));
        }
        return out;
      }
      if (byte < 0x20U) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unescaped control character in JSON string"));
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated escape sequence in JSON string"));
      }
      const char esc = input_[pos_++];
      switch (esc) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          auto high = parse_hex4(input_.substr(pos_, 4));
          if (!high.has_value()) {
            return std::unexpected(high.error());
          }
          pos_ += 4;
          std::uint32_t cp = *high;
          if (cp >= 0xDC00U && cp <= 0xDFFFU) {
            return std::unexpected(Error::make(ErrorCode::invalid_argument, "unexpected low surrogate in JSON string"));
          }
          if (cp >= 0xD800U && cp <= 0xDBFFU) {
            if (input_.substr(pos_, 2) != "\\u") {
              return std::unexpected(Error::make(ErrorCode::invalid_argument, "missing low surrogate in JSON string"));
            }
            pos_ += 2;
            auto low = parse_hex4(input_.substr(pos_, 4));
            if (!low.has_value()) {
              return std::unexpected(low.error());
            }
            pos_ += 4;
            if (*low < 0xDC00U || *low > 0xDFFFU) {
              return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid low surrogate in JSON string"));
            }
            cp = 0x10000U + (((cp - 0xD800U) << 10U) | (*low - 0xDC00U));
          }
          if (cp == 0U) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "NUL unicode escape is forbidden in JSON"));
          }
          append_utf8(out, cp);
          break;
        }
        default:
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid escape character in JSON string"));
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON string"));
  }

  [[nodiscard]] auto parse_number() -> Result<JsonValue> {
    const std::size_t start = pos_;
    if (input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "incomplete JSON number"));
    }
    if (input_[pos_] == '0') {
      ++pos_;
    } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
    } else {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid JSON number"));
    }

    bool is_float = false;
    if (pos_ < input_.size() && input_[pos_] == '.') {
      is_float = true;
      ++pos_;
      const std::size_t frac_start = pos_;
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
      if (pos_ == frac_start) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid fractional JSON number"));
      }
    }
    if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
      is_float = true;
      ++pos_;
      if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
        ++pos_;
      }
      const std::size_t exp_start = pos_;
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
      if (pos_ == exp_start) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid exponent in JSON number"));
      }
    }

    const std::string_view token = input_.substr(start, pos_ - start);
    if (!is_float) {
      std::int64_t ival = 0;
      const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), ival);
      if (ec == std::errc{} && ptr == token.data() + token.size()) {
        return JsonValue{ival};
      }
    }

    double dval = 0.0;
    const auto [dptr, dec] = std::from_chars(token.data(), token.data() + token.size(), dval);
    if (dec != std::errc{} || dptr != token.data() + token.size() || !std::isfinite(dval)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "invalid floating-point JSON number"));
    }
    if (dval == 0.0) {
      dval = 0.0;
    }
    return JsonValue{dval};
  }

  [[nodiscard]] auto parse_array(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    skip_ws();
    JsonArray arr;
    if (pos_ < input_.size() && input_[pos_] == ']') {
      ++pos_;
      return JsonValue{std::move(arr)};
    }
    while (true) {
      skip_ws();
      auto elem = parse_value(depth);
      if (!elem.has_value()) {
        return std::unexpected(elem.error());
      }
      arr.push_back(std::move(*elem));
      skip_ws();
      if (pos_ >= input_.size()) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON array"));
      }
      if (input_[pos_] == ']') {
        ++pos_;
        return JsonValue{std::move(arr)};
      }
      if (input_[pos_] != ',') {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected ',' or ']' in JSON array"));
      }
      ++pos_;
    }
  }

  [[nodiscard]] auto parse_object(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    skip_ws();
    JsonObject obj;
    if (pos_ < input_.size() && input_[pos_] == '}') {
      ++pos_;
      return JsonValue{std::move(obj)};
    }
    while (true) {
      skip_ws();
      auto key = parse_string();
      if (!key.has_value()) {
        return std::unexpected(key.error());
      }
      skip_ws();
      if (pos_ >= input_.size() || input_[pos_] != ':') {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected ':' after JSON object key"));
      }
      ++pos_;
      skip_ws();
      auto val = parse_value(depth);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      auto [it, inserted] = obj.emplace(std::move(*key), std::move(*val));
      if (!inserted) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "duplicate key in JSON object: " + it->first));
      }
      skip_ws();
      if (pos_ >= input_.size()) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON object"));
      }
      if (input_[pos_] == '}') {
        ++pos_;
        return JsonValue{std::move(obj)};
      }
      if (input_[pos_] != ',') {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected ',' or '}' in JSON object"));
      }
      ++pos_;
    }
  }

  std::string_view input_;
  std::size_t pos_{0};
};

void serialize_value(std::string& out, const JsonValue& value) {
  if (value.is_null()) {
    out.append("null");
    return;
  }
  if (value.is_bool()) {
    out.append(value.as_bool() ? "true" : "false");
    return;
  }
  if (value.is_int()) {
    out.append(std::to_string(value.as_int()));
    return;
  }
  if (value.is_double()) {
    double dval = std::get<double>(value.value);
    if (dval == 0.0) {
      dval = 0.0;
    }
    std::array<char, 512> buf{};
    const bool exact_integer = std::isfinite(dval) && std::trunc(dval) == dval;
    const auto [ptr, ec] =
        exact_integer
            ? std::to_chars(buf.data(), buf.data() + buf.size(), dval, std::chars_format::fixed, 0)
            : std::to_chars(buf.data(), buf.data() + buf.size(), dval);
    if (ec == std::errc{}) {
      out.append(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
    } else {
      out.append("0");
    }
    return;
  }
  if (value.is_string()) {
    append_json_string(out, value.as_string());
    return;
  }
  if (value.is_array()) {
    out.push_back('[');
    bool first = true;
    for (const auto& elem : value.as_array()) {
      if (!first) {
        out.push_back(',');
      }
      first = false;
      serialize_value(out, elem);
    }
    out.push_back(']');
    return;
  }
  out.push_back('{');
  bool first = true;
  for (const auto& [k, v] : value.as_object()) {
    if (!first) {
      out.push_back(',');
    }
    first = false;
    append_json_string(out, k);
    out.push_back(':');
    serialize_value(out, v);
  }
  out.push_back('}');
}

}  // namespace

auto parse_json_strict(std::string_view input) -> Result<JsonValue> {
  if (input.size() > MAX_JSON_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "JSON payload exceeds maximum size"));
  }
  Parser parser{input};
  return parser.parse_root();
}

auto to_canonical_json(const JsonValue& value) -> std::string {
  std::string out;
  serialize_value(out, value);
  return out;
}

void append_json_string(std::string& out, std::string_view text) {
  out.push_back('"');
  for (const char ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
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
        if (byte < 0x20U) {
          const auto ubyte = static_cast<unsigned int>(byte);
          out.append("\\u00");
          out.push_back(HEX_DIGITS[(ubyte >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[ubyte & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

auto bytes_to_hex(const std::uint8_t* data, std::size_t size) -> std::string {
  std::string out;
  out.reserve(size * 2);
  for (std::size_t i = 0; i < size; ++i) {
    const auto byte = static_cast<unsigned int>(data[i]);
    out.push_back(HEX_DIGITS[(byte >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[byte & 0x0FU]);
  }
  return out;
}

auto generate_request_id() -> std::string {
  if (sodium_init() < 0) {
    return "";
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x40U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);
  const std::string hex = bytes_to_hex(raw.data(), raw.size());
  std::string uuid;
  uuid.reserve(36);
  uuid.append(hex.substr(0, 8));
  uuid.push_back('-');
  uuid.append(hex.substr(8, 4));
  uuid.push_back('-');
  uuid.append(hex.substr(12, 4));
  uuid.push_back('-');
  uuid.append(hex.substr(16, 4));
  uuid.push_back('-');
  uuid.append(hex.substr(20, 12));
  return uuid;
}

auto trim_ascii(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

}  // namespace cms::control::detail
