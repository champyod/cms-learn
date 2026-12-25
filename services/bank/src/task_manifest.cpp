#include <cms/bank/task_manifest.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cms::bank {
namespace {

constexpr std::size_t MAX_JSON_DEPTH = 32;
constexpr std::int32_t MAX_MANIFEST_BYTES = 1024 * 1024;

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
  enum class Kind : std::uint8_t { null_value, boolean, number, string, array, object };
  Kind kind{Kind::null_value};
  bool boolean{false};
  std::string text;
  std::unique_ptr<JsonArray> array;
  std::unique_ptr<JsonObject> object;
};

class JsonParser {
 public:
  explicit JsonParser(std::string_view input) : input_(input) {}

  auto parse() -> Result<JsonValue> {
    skip_space();
    auto value = parse_value(0);
    if (!value.has_value()) {
      return value;
    }
    skip_space();
    if (pos_ != input_.size()) {
      return invalid("unexpected trailing content in manifest_json");
    }
    return value;
  }

 private:
  auto invalid(std::string_view why) const -> Result<JsonValue> {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "manifest_json: " + std::string{why}));
  }

  void skip_space() {
    while (pos_ < input_.size() && (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                                    input_[pos_] == '\n' || input_[pos_] == '\r')) {
      ++pos_;
    }
  }

  auto parse_value(std::size_t depth) -> Result<JsonValue> {
    if (depth > MAX_JSON_DEPTH) {
      return invalid("nesting depth exceeded");
    }
    if (pos_ >= input_.size()) {
      return invalid("unexpected end of input");
    }
    const char ch = input_[pos_];
    if (ch == '{') {
      return parse_object(depth);
    }
    if (ch == '[') {
      return parse_array(depth);
    }
    if (ch == '"') {
      auto text = parse_string();
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      JsonValue value;
      value.kind = JsonValue::Kind::string;
      value.text = std::move(*text);
      return value;
    }
    if (ch == 't' && input_.substr(pos_, 4) == "true") {
      pos_ += 4;
      JsonValue value;
      value.kind = JsonValue::Kind::boolean;
      value.boolean = true;
      return value;
    }
    if (ch == 'f' && input_.substr(pos_, 5) == "false") {
      pos_ += 5;
      JsonValue value;
      value.kind = JsonValue::Kind::boolean;
      value.boolean = false;
      return value;
    }
    if (ch == 'n' && input_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return JsonValue{};
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      return parse_number();
    }
    return invalid("unexpected token");
  }

  auto parse_number() -> Result<JsonValue> {
    const std::size_t start = pos_;
    if (input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size() || !is_digit(input_[pos_])) {
      return invalid("malformed number");
    }
    while (pos_ < input_.size() && is_digit(input_[pos_])) {
      ++pos_;
    }
    if (pos_ < input_.size() && input_[pos_] == '.') {
      ++pos_;
      if (pos_ >= input_.size() || !is_digit(input_[pos_])) {
        return invalid("malformed number fraction");
      }
      while (pos_ < input_.size() && is_digit(input_[pos_])) {
        ++pos_;
      }
    }
    if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= input_.size() || !is_digit(input_[pos_])) {
        return invalid("malformed number exponent");
      }
      while (pos_ < input_.size() && is_digit(input_[pos_])) {
        ++pos_;
      }
    }
    JsonValue value;
    value.kind = JsonValue::Kind::number;
    value.text = std::string{input_.substr(start, pos_ - start)};
    return value;
  }

  static auto is_digit(char ch) noexcept -> bool { return ch >= '0' && ch <= '9'; }

  static void append_utf8(std::string& out, std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
      out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
      out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
      out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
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

  auto parse_hex4(std::uint32_t& value) -> bool {
    if (pos_ + 4 > input_.size()) {
      return false;
    }
    value = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = input_[pos_ + static_cast<std::size_t>(i)];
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
    return true;
  }

  auto parse_string() -> Result<std::string> {
    ++pos_;
    std::string out;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (static_cast<unsigned char>(ch) < 0x20U) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "manifest_json: control character in string"));
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "manifest_json: unterminated escape"));
      }
      const char esc = input_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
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
          std::uint32_t code = 0;
          if (!parse_hex4(code)) {
            return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                               "manifest_json: malformed unicode escape"));
          }
          if (code >= 0xD800U && code <= 0xDBFFU) {
            if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
              return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                                 "manifest_json: lone high surrogate"));
            }
            pos_ += 2;
            std::uint32_t low = 0;
            if (!parse_hex4(low) || low < 0xDC00U || low > 0xDFFFU) {
              return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                                 "manifest_json: malformed surrogate pair"));
            }
            code = 0x10000U + ((code - 0xD800U) << 10U) + (low - 0xDC00U);
          } else if (code >= 0xDC00U && code <= 0xDFFFU) {
            return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                               "manifest_json: lone low surrogate"));
          }
          append_utf8(out, code);
          break;
        }
        default:
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "manifest_json: invalid escape"));
      }
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json: unterminated string"));
  }

  auto parse_array(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    JsonValue value;
    value.kind = JsonValue::Kind::array;
    value.array = std::make_unique<JsonArray>();
    skip_space();
    if (pos_ < input_.size() && input_[pos_] == ']') {
      ++pos_;
      return value;
    }
    while (true) {
      skip_space();
      auto item = parse_value(depth + 1);
      if (!item.has_value()) {
        return item;
      }
      value.array->push_back(std::move(*item));
      skip_space();
      if (pos_ >= input_.size()) {
        return invalid("unterminated array");
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == ']') {
        ++pos_;
        return value;
      }
      return invalid("expected ',' or ']' in array");
    }
  }

  auto parse_object(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    JsonValue value;
    value.kind = JsonValue::Kind::object;
    value.object = std::make_unique<JsonObject>();
    skip_space();
    if (pos_ < input_.size() && input_[pos_] == '}') {
      ++pos_;
      return value;
    }
    while (true) {
      skip_space();
      if (pos_ >= input_.size() || input_[pos_] != '"') {
        return invalid("expected object key string");
      }
      auto key = parse_string();
      if (!key.has_value()) {
        return std::unexpected(key.error());
      }
      skip_space();
      if (pos_ >= input_.size() || input_[pos_] != ':') {
        return invalid("expected ':' after object key");
      }
      ++pos_;
      skip_space();
      auto item = parse_value(depth + 1);
      if (!item.has_value()) {
        return item;
      }
      for (const auto& [existing, ignored] : *value.object) {
        (void)ignored;
        if (existing == *key) {
          return invalid("duplicate object key");
        }
      }
      value.object->emplace_back(std::move(*key), std::move(*item));
      skip_space();
      if (pos_ >= input_.size()) {
        return invalid("unterminated object");
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == '}') {
        ++pos_;
        return value;
      }
      return invalid("expected ',' or '}' in object");
    }
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto to_json(const JsonValue& value, std::string& out) -> void {
  switch (value.kind) {
    case JsonValue::Kind::null_value:
      out.append("null");
      return;
    case JsonValue::Kind::boolean:
      out.append(value.boolean ? "true" : "false");
      return;
    case JsonValue::Kind::number:
      out.append(value.text);
      return;
    case JsonValue::Kind::string:
      out.push_back('"');
      for (const char ch : value.text) {
        switch (ch) {
          case '"':
            out.append("\\\"");
            break;
          case '\\':
            out.append("\\\\");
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
            if (static_cast<unsigned char>(ch) < 0x20U) {
              out.append("\\u00");
              static constexpr char HEX[] = "0123456789abcdef";
              const auto byte = static_cast<unsigned int>(static_cast<unsigned char>(ch));
              out.push_back(HEX[(byte >> 4U) & 0x0FU]);
              out.push_back(HEX[byte & 0x0FU]);
            } else {
              out.push_back(ch);
            }
        }
      }
      out.push_back('"');
      return;
    case JsonValue::Kind::array:
      out.push_back('[');
      for (std::size_t i = 0; i < value.array->size(); ++i) {
        if (i > 0U) {
          out.push_back(',');
        }
        to_json((*value.array)[i], out);
      }
      out.push_back(']');
      return;
    case JsonValue::Kind::object:
      out.push_back('{');
      for (std::size_t i = 0; i < value.object->size(); ++i) {
        if (i > 0U) {
          out.push_back(',');
        }
        JsonValue key;
        key.kind = JsonValue::Kind::string;
        key.text = (*value.object)[i].first;
        to_json(key, out);
        out.push_back(':');
        to_json((*value.object)[i].second, out);
      }
      out.push_back('}');
      return;
  }
}

auto field_of(const JsonValue& object, std::string_view key) -> const JsonValue* {
  if (object.kind != JsonValue::Kind::object) {
    return nullptr;
  }
  for (const auto& [name, value] : *object.object) {
    if (name == key) {
      return &value;
    }
  }
  return nullptr;
}

auto fail(std::string_view key, std::string_view reason) -> std::unexpected<Error> {
  return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                     "manifest_json." + std::string{key} + ": " +
                                         std::string{reason}));
}

auto read_string(const JsonValue& object, std::string_view key, std::string& out,
                 bool required = true) -> Result<void> {
  const auto* value = field_of(object, key);
  if (value == nullptr) {
    return required ? Result<void>{fail(key, "is required")} : Result<void>{};
  }
  if (value->kind != JsonValue::Kind::string) {
    return fail(key, "must be a string");
  }
  out = value->text;
  return {};
}

auto read_int(const JsonValue& object, std::string_view key, std::int32_t& out,
              bool required = true) -> Result<void> {
  const auto* value = field_of(object, key);
  if (value == nullptr) {
    return required ? Result<void>{fail(key, "is required")} : Result<void>{};
  }
  if (value->kind != JsonValue::Kind::number) {
    return fail(key, "must be an integer");
  }
  std::int32_t parsed = 0;
  const auto [ptr, ec] =
      std::from_chars(value->text.data(), value->text.data() + value->text.size(), parsed);
  if (ec != std::errc{} || ptr != value->text.data() + value->text.size()) {
    return fail(key, "must be an integer");
  }
  out = parsed;
  return {};
}

auto read_string_array(const JsonValue& object, std::string_view key,
                       std::vector<std::string>& out, bool required = true) -> Result<void> {
  const auto* value = field_of(object, key);
  if (value == nullptr) {
    return required ? Result<void>{fail(key, "is required")} : Result<void>{};
  }
  if (value->kind != JsonValue::Kind::array) {
    return fail(key, "must be an array");
  }
  std::vector<std::string> items;
  for (const auto& entry : *value->array) {
    if (entry.kind != JsonValue::Kind::string || entry.text.empty()) {
      return fail(key, "entries must be non-empty strings");
    }
    items.push_back(entry.text);
  }
  out = std::move(items);
  return {};
}

auto read_nested_string(const JsonValue& object, std::string_view outer, std::string_view inner,
                        std::string& out) -> Result<void> {
  const auto* parent = field_of(object, outer);
  if (parent == nullptr) {
    return fail(outer, "is required");
  }
  if (parent->kind != JsonValue::Kind::object) {
    return fail(outer, "must be an object");
  }
  return read_string(*parent, inner, out);
}

auto parse_examples(const JsonValue& root, std::vector<ManifestExample>& out) -> Result<void> {
  const auto* value = field_of(root, "examples");
  if (value == nullptr) {
    return {};
  }
  if (value->kind != JsonValue::Kind::array) {
    return fail("examples", "must be an array");
  }
  for (const auto& entry : *value->array) {
    if (entry.kind != JsonValue::Kind::object) {
      return fail("examples", "entries must be objects with input and output");
    }
    ManifestExample example;
    auto input = read_string(entry, "input", example.input);
    if (!input.has_value()) {
      return input;
    }
    auto output = read_string(entry, "output", example.output);
    if (!output.has_value()) {
      return output;
    }
    out.push_back(std::move(example));
  }
  return {};
}

}  // namespace

auto parse_task_manifest(std::string_view manifest_json) -> Result<TaskManifest> {
  if (manifest_json.empty() || manifest_json.size() > static_cast<std::size_t>(MAX_MANIFEST_BYTES)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json must be non-empty and at most 1 MiB"));
  }
  auto parsed = JsonParser(manifest_json).parse();
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (parsed->kind != JsonValue::Kind::object) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json must be a JSON object"));
  }
  TaskManifest out;
  const auto* id = field_of(*parsed, "id");
  const auto* task_id = field_of(*parsed, "task_id");
  const auto& id_value = id != nullptr ? *id : (task_id != nullptr ? *task_id : *parsed);
  if (id == nullptr && task_id == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json.id is required"));
  }
  if (id_value.kind != JsonValue::Kind::string || id_value.text.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json.id must be a non-empty string"));
  }
  out.task_id = id_value.text;

  const auto* title = field_of(*parsed, "title");
  if (title == nullptr || title->kind != JsonValue::Kind::object) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json.title is required"));
  }
  if (auto r = read_string(*title, "en", out.title_en); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_string(*title, "th", out.title_th); !r.has_value()) {
    return std::unexpected(r.error());
  }

  if (auto r = read_string_array(*parsed, "topics", out.topic_ids); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_int(*parsed, "difficulty", out.difficulty); !r.has_value()) {
    return std::unexpected(r.error());
  }

  const auto* limits = field_of(*parsed, "limits");
  if (limits == nullptr || limits->kind != JsonValue::Kind::object) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest_json.limits is required"));
  }
  if (auto r = read_int(*limits, "time_ms", out.time_limit_ms); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_int(*limits, "memory_used_mb", out.memory_used_limit_mb); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_int(*limits, "memory_reserved_mb", out.memory_reserved_limit_mb);
      !r.has_value()) {
    return std::unexpected(r.error());
  }

  std::string checker_kind;
  if (auto r = read_nested_string(*parsed, "checker", "kind", checker_kind); !r.has_value()) {
    return std::unexpected(r.error());
  }
  out.checker_kind = checker_kind;

  std::string origin_kind;
  if (const auto* origin = field_of(*parsed, "origin"); origin != nullptr) {
    if (auto r = read_nested_string(*parsed, "origin", "kind", origin_kind); !r.has_value()) {
      return std::unexpected(r.error());
    }
    out.origin = origin_kind;
  }

  if (auto r = read_string(*parsed, "task_kind", out.task_kind, false); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_int(*parsed, "points", out.points, false); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_string_array(*parsed, "allowed_languages", out.allowed_languages, false);
      !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (out.allowed_languages.empty()) {
    out.allowed_languages = {"c17", "cpp17", "cpp20", "python3_cpython", "java_lts", "rust"};
  }

  if (const auto* subtasks = field_of(*parsed, "subtasks"); subtasks != nullptr) {
    if (subtasks->kind != JsonValue::Kind::array) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "manifest_json.subtasks must be an array"));
    }
    to_json(*subtasks, out.subtasks_json);
  }

  if (const auto* statements = field_of(*parsed, "statements"); statements != nullptr) {
    if (statements->kind != JsonValue::Kind::object) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "manifest_json.statements must be an object"));
    }
    if (auto r = read_string(*statements, "en", out.statement_en_markdown, false);
        !r.has_value()) {
      return std::unexpected(r.error());
    }
    if (auto r = read_string(*statements, "th", out.statement_th_markdown, false);
        !r.has_value()) {
      return std::unexpected(r.error());
    }
  }
  if (out.statement_en_markdown.empty()) {
    if (auto r = read_string(*parsed, "statement_en_markdown", out.statement_en_markdown, false);
        !r.has_value()) {
      return std::unexpected(r.error());
    }
  }
  if (out.statement_th_markdown.empty()) {
    if (auto r = read_string(*parsed, "statement_th_markdown", out.statement_th_markdown, false);
        !r.has_value()) {
      return std::unexpected(r.error());
    }
  }
  if (out.statement_en_markdown.empty() || out.statement_th_markdown.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "manifest_json.statements.en and manifest_json.statements.th are required"));
  }
  if (auto r = parse_examples(*parsed, out.examples); !r.has_value()) {
    return std::unexpected(r.error());
  }
  if (auto r = read_string(*parsed, "starter_source", out.starter_source, false); !r.has_value()) {
    return std::unexpected(r.error());
  }
  return out;
}

auto encode_examples_json(const std::vector<ManifestExample>& examples) -> std::string {
  std::string out = "[";
  for (std::size_t i = 0; i < examples.size(); ++i) {
    if (i > 0U) {
      out.push_back(',');
    }
    JsonValue object;
    object.kind = JsonValue::Kind::object;
    object.object = std::make_unique<JsonObject>();
    JsonValue input;
    input.kind = JsonValue::Kind::string;
    input.text = examples[i].input;
    JsonValue output;
    output.kind = JsonValue::Kind::string;
    output.text = examples[i].output;
    object.object->emplace_back("input", std::move(input));
    object.object->emplace_back("output", std::move(output));
    to_json(object, out);
  }
  out.push_back(']');
  return out;
}

auto parse_examples_json(std::string_view examples_json)
    -> Result<std::vector<ManifestExample>> {
  auto parsed = JsonParser(examples_json).parse();
  if (!parsed.has_value()) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed examples_json"));
  }
  if (parsed->kind == JsonValue::Kind::null_value ||
      (parsed->kind == JsonValue::Kind::array && parsed->array->empty())) {
    return std::vector<ManifestExample>{};
  }
  if (parsed->kind != JsonValue::Kind::array) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed examples_json"));
  }
  std::vector<ManifestExample> out;
  for (const auto& entry : *parsed->array) {
    if (entry.kind != JsonValue::Kind::object) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed examples_json entry"));
    }
    ManifestExample example;
    if (auto r = read_string(entry, "input", example.input); !r.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed examples_json input"));
    }
    if (auto r = read_string(entry, "output", example.output); !r.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed examples_json output"));
    }
    out.push_back(std::move(example));
  }
  return out;
}

auto encode_subtasks_json(std::span<const ManifestSubtask> subtasks) -> std::string {
  std::string out = "[";
  for (std::size_t i = 0; i < subtasks.size(); ++i) {
    if (i > 0U) {
      out.push_back(',');
    }
    out.append("{\"position\":");
    out.append(std::to_string(subtasks[i].position));
    out.append(",\"points\":");
    out.append(std::to_string(subtasks[i].points));
    out.append(",\"depends_on_positions\":[");
    for (std::size_t d = 0; d < subtasks[i].depends_on_positions.size(); ++d) {
      if (d > 0U) {
        out.push_back(',');
      }
      out.append(std::to_string(subtasks[i].depends_on_positions[d]));
    }
    out.append("],\"test_count\":");
    out.append(std::to_string(subtasks[i].test_count));
    out.push_back('}');
  }
  out.push_back(']');
  return out;
}

auto parse_subtasks_json(std::string_view subtasks_json)
    -> Result<std::vector<ManifestSubtask>> {
  auto parsed = JsonParser(subtasks_json).parse();
  if (!parsed.has_value() || parsed->kind != JsonValue::Kind::array) {
    return std::unexpected(Error::make(ErrorCode::internal, "malformed subtasks_json"));
  }
  std::vector<ManifestSubtask> out;
  for (const auto& entry : *parsed->array) {
    if (entry.kind != JsonValue::Kind::object) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtasks_json entry"));
    }
    ManifestSubtask item;
    if (auto r = read_int(entry, "position", item.position, false); !r.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask position"));
    }
    if (auto r = read_int(entry, "points", item.points, false); !r.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask points"));
    }
    if (auto r = read_int(entry, "test_count", item.test_count, false); !r.has_value()) {
      return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask test_count"));
    }
    if (const auto* deps = field_of(entry, "depends_on_positions"); deps != nullptr) {
      if (deps->kind != JsonValue::Kind::array) {
        return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask depends_on"));
      }
      for (const auto& dep : *deps->array) {
        std::int32_t value = 0;
        if (dep.kind != JsonValue::Kind::number) {
          return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask dependency"));
        }
        const auto [ptr, ec] =
            std::from_chars(dep.text.data(), dep.text.data() + dep.text.size(), value);
        if (ec != std::errc{} || ptr != dep.text.data() + dep.text.size()) {
          return std::unexpected(Error::make(ErrorCode::internal, "malformed subtask dependency"));
        }
        item.depends_on_positions.push_back(value);
      }
    }
    out.push_back(std::move(item));
  }
  return out;
}

auto task_difficulty_label(std::int32_t difficulty) -> std::string_view {
  if (difficulty <= 1400) {
    return "easy";
  }
  if (difficulty <= 2400) {
    return "medium";
  }
  return "hard";
}

auto canonical_language_token(std::string_view stored) -> std::string_view {
  while (!stored.empty() && (stored.front() == ' ' || stored.front() == '\t')) {
    stored.remove_prefix(1);
  }
  while (!stored.empty() && (stored.back() == ' ' || stored.back() == '\t')) {
    stored.remove_suffix(1);
  }
  std::string lower;
  lower.reserve(stored.size());
  for (const char ch : stored) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  for (const auto& spec : LANGUAGE_SPECS) {
    if (lower == spec.token) {
      return spec.token;
    }
  }
  if (lower == "c") {
    return "c17";
  }
  if (lower == "cpp" || lower == "c++") {
    return "cpp17";
  }
  if (lower == "python" || lower == "python3") {
    return "python3_cpython";
  }
  if (lower == "java") {
    return "java_lts";
  }
  return {};
}

auto language_tokens(std::span<const std::string> allowed_languages) -> std::vector<std::string> {
  std::vector<std::string> tokens;
  const auto add = [&](std::string_view token) {
    if (std::ranges::find(tokens, token) == tokens.end()) {
      tokens.emplace_back(token);
    }
  };
  for (const auto& language : allowed_languages) {
    const auto token = canonical_language_token(language);
    if (token.empty()) {
      continue;
    }
    add(token);
  }
  return tokens;
}

}  // namespace cms::bank
