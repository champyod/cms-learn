#include <cms/gateway/json.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway {
namespace {

constexpr char HEX_DIGITS[] = "0123456789abcdef";

void append_code_point(std::string& out, std::uint32_t code_point) {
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

bool is_hex(char character) {
  return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
         (character >= 'A' && character <= 'F');
}

int hex_value(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  return character - 'A' + 10;
}

class FlatParser {
 public:
  explicit FlatParser(std::string_view text) : text_(text) {}

  bool parse(std::vector<std::pair<std::string, std::string>>& fields) {
    skip_space();
    if (!consume('{')) {
      return false;
    }
    skip_space();
    if (consume('}')) {
      return at_end();
    }
    while (true) {
      skip_space();
      std::string key;
      if (!parse_string(key)) {
        return false;
      }
      skip_space();
      if (!consume(':')) {
        return false;
      }
      skip_space();
      std::string value;
      if (!parse_string(value)) {
        return false;
      }
      fields.emplace_back(std::move(key), std::move(value));
      skip_space();
      if (consume('}')) {
        return at_end();
      }
      if (!consume(',')) {
        return false;
      }
    }
  }

 private:
  void skip_space() {
    while (index_ < text_.size() &&
           (text_[index_] == ' ' || text_[index_] == '\t' || text_[index_] == '\n' ||
            text_[index_] == '\r')) {
      ++index_;
    }
  }

  bool at_end() {
    skip_space();
    return index_ == text_.size();
  }

  bool consume(char expected) {
    if (index_ < text_.size() && text_[index_] == expected) {
      ++index_;
      return true;
    }
    return false;
  }

  bool parse_string(std::string& out) {
    if (!consume('"')) {
      return false;
    }
    while (index_ < text_.size()) {
      const char character = text_[index_++];
      if (character == '"') {
        return true;
      }
      if (static_cast<unsigned char>(character) < 0x20) {
        return false;
      }
      if (character != '\\') {
        out.push_back(character);
        continue;
      }
      if (index_ >= text_.size()) {
        return false;
      }
      const char escape = text_[index_++];
      switch (escape) {
        case '"':
        case '\\':
        case '/':
          out.push_back(escape);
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
          if (index_ + 4 > text_.size()) {
            return false;
          }
          std::uint32_t code_point = 0;
          for (int digit_index = 0; digit_index < 4; ++digit_index) {
            const char hex = text_[index_ + static_cast<std::size_t>(digit_index)];
            if (!is_hex(hex)) {
              return false;
            }
            code_point = (code_point << 4U) | static_cast<std::uint32_t>(hex_value(hex));
          }
          index_ += 4;
          append_code_point(out, code_point);
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  std::string_view text_;
  std::size_t index_{0};
};

}  // namespace

std::string json_quote(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  for (const char character : text) {
    switch (character) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(character) < 0x20) {
          out += "\\u00";
          const auto byte = static_cast<unsigned int>(static_cast<unsigned char>(character));
          out.push_back(HEX_DIGITS[(byte >> 4U) & 0x0fU]);
          out.push_back(HEX_DIGITS[byte & 0x0fU]);
        } else {
          out.push_back(character);
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

JsonWriter::JsonWriter() = default;

void JsonWriter::separate_value() {
  if (has_value_.empty()) {
    return;
  }
  if (has_value_.back()) {
    out_.push_back(',');
  } else {
    has_value_.back() = true;
  }
}

JsonWriter& JsonWriter::begin_object() {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_.push_back('{');
  has_value_.push_back(false);
  return *this;
}

JsonWriter& JsonWriter::end_object() {
  out_.push_back('}');
  has_value_.pop_back();
  return *this;
}

JsonWriter& JsonWriter::begin_array() {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_.push_back('[');
  has_value_.push_back(false);
  return *this;
}

JsonWriter& JsonWriter::end_array() {
  out_.push_back(']');
  has_value_.pop_back();
  return *this;
}

JsonWriter& JsonWriter::key(std::string_view name) {
  separate_value();
  out_ += json_quote(name);
  out_.push_back(':');
  after_key_ = true;
  return *this;
}

JsonWriter& JsonWriter::string(std::string_view value) {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_ += json_quote(value);
  return *this;
}

JsonWriter& JsonWriter::number(std::int64_t value) {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_ += std::to_string(value);
  return *this;
}

JsonWriter& JsonWriter::boolean(bool value) {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_ += value ? "true" : "false";
  return *this;
}

JsonWriter& JsonWriter::null_value() {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_ += "null";
  return *this;
}

JsonWriter& JsonWriter::raw(std::string_view json) {
  if (after_key_) {
    after_key_ = false;
  } else {
    separate_value();
  }
  out_ += json;
  return *this;
}

bool parse_flat_json_strings(std::string_view json,
                             std::vector<std::pair<std::string, std::string>>& fields) {
  FlatParser parser(json);
  return parser.parse(fields);
}

}  // namespace cms::gateway
