#include <cms/judge/polyglot.hpp>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cms::judge::nsjail {
namespace {

constexpr std::size_t MAX_JSON_DEPTH = 16;

struct JsonValue;

using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
  using Storage = std::variant<std::nullptr_t, bool, std::int64_t, std::string, JsonArray, JsonObject>;
  Storage value{nullptr};

  [[nodiscard]] auto is_object() const noexcept -> bool {
    return std::holds_alternative<JsonObject>(value);
  }
  [[nodiscard]] auto is_array() const noexcept -> bool {
    return std::holds_alternative<JsonArray>(value);
  }
  [[nodiscard]] auto is_string() const noexcept -> bool {
    return std::holds_alternative<std::string>(value);
  }
  [[nodiscard]] auto is_int() const noexcept -> bool {
    return std::holds_alternative<std::int64_t>(value);
  }
  [[nodiscard]] auto is_bool() const noexcept -> bool {
    return std::holds_alternative<bool>(value);
  }
  [[nodiscard]] auto as_object() const -> const JsonObject& { return std::get<JsonObject>(value); }
  [[nodiscard]] auto as_array() const -> const JsonArray& { return std::get<JsonArray>(value); }
  [[nodiscard]] auto as_string() const -> const std::string& { return std::get<std::string>(value); }
  [[nodiscard]] auto as_int() const -> std::int64_t { return std::get<std::int64_t>(value); }
  [[nodiscard]] auto as_bool() const -> bool { return std::get<bool>(value); }
};

auto fail(std::string_view message) -> std::unexpected<Error> {
  return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
}

class JsonParser {
 public:
  explicit JsonParser(std::string_view input) noexcept : input_(input) {}

  [[nodiscard]] auto parse() -> Result<JsonValue> {
    skip_space();
    auto value = parse_value(0);
    if (!value.has_value()) {
      return value;
    }
    skip_space();
    if (pos_ != input_.size()) {
      return fail("trailing characters after JSON value");
    }
    return value;
  }

 private:
  void skip_space() noexcept {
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
      return fail("JSON nesting exceeds maximum depth");
    }
    if (pos_ >= input_.size()) {
      return fail("unexpected end of JSON input");
    }
    const char ch = input_[pos_];
    if (ch == '{') {
      return parse_object(depth + 1);
    }
    if (ch == '[') {
      return parse_array(depth + 1);
    }
    if (ch == '"') {
      auto text = parse_string();
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      return JsonValue{std::move(*text)};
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
    return fail("unexpected character in JSON");
  }

  [[nodiscard]] auto parse_literal(std::string_view literal, JsonValue value) -> Result<JsonValue> {
    if (input_.substr(pos_, literal.size()) != literal) {
      return fail("malformed JSON literal");
    }
    pos_ += literal.size();
    return value;
  }

  [[nodiscard]] auto parse_number() -> Result<JsonValue> {
    const auto start = pos_;
    if (input_[pos_] == '-') {
      ++pos_;
    }
    const auto digits_start = pos_;
    while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
      ++pos_;
    }
    if (digits_start == pos_) {
      return fail("malformed JSON number");
    }
    if (pos_ < input_.size() &&
        (input_[pos_] == '.' || input_[pos_] == 'e' || input_[pos_] == 'E')) {
      return fail("fractional numbers are not supported in the judge manifest");
    }
    auto value = std::int64_t{0};
    const auto text = input_.substr(start, pos_ - start);
    const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
    if (converted.ec != std::errc{} || converted.ptr != text.data() + text.size()) {
      return fail("JSON integer out of range");
    }
    return JsonValue{value};
  }

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return fail("expected JSON string");
    }
    ++pos_;
    auto out = std::string{};
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (static_cast<unsigned char>(ch) < 0x20U) {
        return fail("control character in JSON string");
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return fail("truncated JSON escape");
      }
      const char escape = input_[pos_++];
      switch (escape) {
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
        default:
          return fail("unsupported JSON string escape");
      }
    }
    return fail("unterminated JSON string");
  }

  [[nodiscard]] auto parse_array(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    auto items = JsonArray{};
    skip_space();
    if (pos_ < input_.size() && input_[pos_] == ']') {
      ++pos_;
      return JsonValue{std::move(items)};
    }
    while (true) {
      skip_space();
      auto item = parse_value(depth);
      if (!item.has_value()) {
        return item;
      }
      items.push_back(std::move(*item));
      skip_space();
      if (pos_ >= input_.size()) {
        return fail("unterminated JSON array");
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == ']') {
        ++pos_;
        return JsonValue{std::move(items)};
      }
      return fail("expected ',' or ']' in JSON array");
    }
  }

  [[nodiscard]] auto parse_object(std::size_t depth) -> Result<JsonValue> {
    ++pos_;
    auto members = JsonObject{};
    skip_space();
    if (pos_ < input_.size() && input_[pos_] == '}') {
      ++pos_;
      return JsonValue{std::move(members)};
    }
    while (true) {
      skip_space();
      auto key = parse_string();
      if (!key.has_value()) {
        return std::unexpected(key.error());
      }
      skip_space();
      if (pos_ >= input_.size() || input_[pos_] != ':') {
        return fail("expected ':' after JSON object key");
      }
      ++pos_;
      skip_space();
      auto value = parse_value(depth);
      if (!value.has_value()) {
        return value;
      }
      if (!members.emplace(std::move(*key), std::move(*value)).second) {
        return fail("duplicate JSON object key");
      }
      skip_space();
      if (pos_ >= input_.size()) {
        return fail("unterminated JSON object");
      }
      if (input_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (input_[pos_] == '}') {
        ++pos_;
        return JsonValue{std::move(members)};
      }
      return fail("expected ',' or '}' in JSON object");
    }
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto require_string(const JsonObject& object, std::string_view key, std::string& out) -> Result<void> {
  const auto found = object.find(std::string{key});
  if (found == object.end() || !found->second.is_string()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest field " + std::string{key} + " must be a string"));
  }
  out = found->second.as_string();
  return {};
}

auto string_array(const JsonValue& value, std::string_view field)
    -> Result<std::vector<std::string>> {
  if (!value.is_array() || value.as_array().empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "manifest field " + std::string{field} +
                                           " must be a non-empty string array"));
  }
  auto out = std::vector<std::string>{};
  for (const auto& item : value.as_array()) {
    if (!item.is_string() || item.as_string().empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "manifest field " + std::string{field} +
                                             " must contain non-empty strings"));
    }
    out.push_back(item.as_string());
  }
  return out;
}

auto parse_profile(const JsonValue& value, std::int32_t index) -> Result<PolyglotProfile> {
  if (!value.is_object()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "language entry " + std::to_string(index) + " must be an object"));
  }
  const auto& object = value.as_object();
  auto profile = PolyglotProfile{};
  auto id = std::string{};
  if (auto read = require_string(object, "id", id); !read.has_value()) {
    return std::unexpected(read.error());
  }
  auto parsed = wire::parse_language_token(id);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  profile.language = *parsed;
  profile.id_token = id;
  if (auto read = require_string(object, "kind", profile.kind); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (profile.kind != "native" && profile.kind != "interpreted" && profile.kind != "jvm") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "language " + id + " kind must be native, interpreted, or jvm"));
  }
  if (auto read = require_string(object, "source_filename", profile.source_filename);
      !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (profile.source_filename.empty() || profile.source_filename.find('/') != std::string::npos ||
      profile.source_filename == "." || profile.source_filename == "..") {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "language " + id + " source_filename must be a single file name"));
  }
  if (const auto binary = object.find("binary_name"); binary != object.end()) {
    if (!binary->second.is_string()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "language " + id + " binary_name must be a string"));
    }
    profile.binary_name = binary->second.as_string();
  }
  if (auto read = require_string(object, "kafel_compile", profile.kafel_compile);
      !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (auto read = require_string(object, "kafel_run", profile.kafel_run); !read.has_value()) {
    return std::unexpected(read.error());
  }
  const auto compile = object.find("compile_argv");
  const auto run = object.find("run_argv");
  if (compile == object.end() || run == object.end()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "language " + id + " requires compile_argv and run_argv"));
  }
  auto compile_argv = string_array(compile->second, "compile_argv");
  auto run_argv = string_array(run->second, "run_argv");
  if (!compile_argv.has_value() || !run_argv.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "language " + id + " argv templates are malformed"));
  }
  profile.compile_argv = std::move(*compile_argv);
  profile.run_argv = std::move(*run_argv);
  if (profile.kind == "native" && profile.binary_name.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "native language " + id + " requires binary_name"));
  }
  return profile;
}

auto parse_program(const JsonValue& value, std::string_view name)
    -> Result<SandboxProgramProfile> {
  if (!value.is_object()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "sandbox_programs." + std::string{name} + " must be an object"));
  }
  const auto& object = value.as_object();
  auto profile = SandboxProgramProfile{};
  const auto argv = object.find("argv");
  if (argv == object.end()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "sandbox_programs." + std::string{name} + " requires argv"));
  }
  auto parsed_argv = string_array(argv->second, "argv");
  if (!parsed_argv.has_value()) {
    return std::unexpected(parsed_argv.error());
  }
  profile.argv = std::move(*parsed_argv);
  if (auto read = require_string(object, "kafel", profile.kafel); !read.has_value()) {
    return std::unexpected(read.error());
  }
  for (const auto key : {"network_isolated", "clone_newnet"}) {
    const auto found = object.find(key);
    if (found == object.end() || !found->second.is_bool() || !found->second.as_bool()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "sandbox_programs." + std::string{name} + " must set " +
                                             key + " to true"));
    }
  }
  profile.network_isolated = true;
  profile.clone_newnet = true;
  return profile;
}

auto parse_limits(const JsonValue& value) -> Result<ManifestLimits> {
  if (!value.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest limits must be an object"));
  }
  const auto& object = value.as_object();
  auto limits = ManifestLimits{};
  auto read_int = [&object](std::string_view key, std::int64_t& target) -> Result<void> {
    const auto found = object.find(std::string{key});
    if (found == object.end() || !found->second.is_int() || found->second.as_int() <= 0) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "manifest limits." + std::string{key} +
                                             " must be a positive integer"));
    }
    target = found->second.as_int();
    return {};
  };
  if (auto read = read_int("rlimit_nproc", limits.rlimit_nproc); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (auto read = read_int("rlimit_nofile", limits.rlimit_nofile); !read.has_value()) {
    return std::unexpected(read.error());
  }
  for (const auto key : {"read_only_rootfs", "writable_workdir", "clone_newnet"}) {
    const auto found = object.find(key);
    if (found == object.end() || !found->second.is_bool() || !found->second.as_bool()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "manifest limits." + std::string{key} + " must be true"));
    }
  }
  auto source = std::string{"rootfs_source"};
  auto target = std::string{"rootfs_target"};
  if (auto read = require_string(object, "rootfs_source", source); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (auto read = require_string(object, "rootfs_target", target); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (source.empty() || source.find('\n') != std::string::npos || target.empty() ||
      target.find('\n') != std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "manifest rootfs paths are malformed"));
  }
  limits.rootfs_source = source;
  limits.rootfs_target = target;
  if (auto read = require_string(object, "workdir", limits.workdir); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (limits.workdir.empty() || limits.workdir.front() != '/') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "manifest workdir must be an absolute sandbox path"));
  }
  return limits;
}

}  // namespace

auto parse_polyglot_manifest(std::string_view json_text) -> Result<PolyglotManifest> {
  if (json_text.size() > MAX_MANIFEST_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "polyglot manifest exceeds 256 KiB"));
  }
  auto parser = JsonParser{json_text};
  auto root = parser.parse();
  if (!root.has_value()) {
    return std::unexpected(root.error());
  }
  if (!root->is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "polyglot manifest must be a JSON object"));
  }
  const auto& object = root->as_object();
  auto manifest = PolyglotManifest{};
  const auto version = object.find("schema_version");
  if (version == object.end() || !version->second.is_int() ||
      version->second.as_int() != POLYGLOT_MANIFEST_SCHEMA) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "polyglot manifest schema_version must be 1"));
  }
  manifest.schema_version = POLYGLOT_MANIFEST_SCHEMA;
  if (auto read = require_string(object, "sandbox_profile_version", manifest.sandbox_profile_version);
      !read.has_value()) {
    return std::unexpected(read.error());
  }
  if (manifest.sandbox_profile_version.empty() ||
      manifest.sandbox_profile_version.size() > 64) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "manifest sandbox_profile_version is malformed"));
  }
  const auto limits = object.find("limits");
  if (limits == object.end()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "polyglot manifest requires limits"));
  }
  auto parsed_limits = parse_limits(limits->second);
  if (!parsed_limits.has_value()) {
    return std::unexpected(parsed_limits.error());
  }
  manifest.limits = *parsed_limits;
  const auto languages = object.find("languages");
  if (languages == object.end() || !languages->second.is_array()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "polyglot manifest requires a languages array"));
  }
  auto seen = std::map<wire::LanguageId, bool>{};
  for (std::size_t index = 0; index < languages->second.as_array().size(); ++index) {
    auto profile = parse_profile(languages->second.as_array()[index], static_cast<std::int32_t>(index));
    if (!profile.has_value()) {
      return std::unexpected(profile.error());
    }
    if (seen.contains(profile->language)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "duplicate language profile " + profile->id_token));
    }
    seen.emplace(profile->language, true);
    manifest.languages.push_back(std::move(*profile));
  }
  if (manifest.languages.size() != POLYGLOT_PROFILE_COUNT) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "polyglot manifest must declare all ten language profiles"));
  }
  for (const auto language : {wire::LanguageId::c17, wire::LanguageId::cpp11,
                              wire::LanguageId::cpp14, wire::LanguageId::cpp17,
                              wire::LanguageId::cpp20, wire::LanguageId::cpp23,
                              wire::LanguageId::python3_cpython, wire::LanguageId::python3_pypy,
                              wire::LanguageId::java_lts, wire::LanguageId::rust}) {
    if (!seen.contains(language)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "polyglot manifest is missing language " +
                                             std::string{wire::language_token(language)}));
    }
  }
  const auto programs = object.find("sandbox_programs");
  if (programs == object.end() || !programs->second.is_object()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "polyglot manifest requires sandbox_programs"));
  }
  const auto& program_object = programs->second.as_object();
  const auto checker = program_object.find("checker");
  const auto interactor = program_object.find("interactor");
  if (checker == program_object.end() || interactor == program_object.end()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "sandbox_programs requires checker and interactor"));
  }
  auto parsed_checker = parse_program(checker->second, "checker");
  auto parsed_interactor = parse_program(interactor->second, "interactor");
  if (!parsed_checker.has_value() || !parsed_interactor.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "sandbox_programs checker/interactor entries are malformed"));
  }
  manifest.checker = std::move(*parsed_checker);
  manifest.interactor = std::move(*parsed_interactor);
  return manifest;
}

auto load_polyglot_manifest(const std::filesystem::path& path) -> Result<PolyglotManifest> {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "polyglot manifest cannot be opened: " + path.string()));
  }
  auto text = std::string{};
  auto buffer = std::array<char, 4096>{};
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0) {
      text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    if (text.size() > MAX_MANIFEST_BYTES) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "polyglot manifest exceeds 256 KiB"));
    }
  }
  return parse_polyglot_manifest(text);
}

auto find_profile(const PolyglotManifest& manifest, wire::LanguageId language)
    -> Result<const PolyglotProfile*> {
  for (const auto& profile : manifest.languages) {
    if (profile.language == language) {
      return &profile;
    }
  }
  return std::unexpected(Error::make(ErrorCode::not_found,
                                     "no polyglot profile for " +
                                         std::string{wire::language_token(language)}));
}

auto expand_argv(const std::vector<std::string>& template_argv,
                 const std::map<std::string, std::string>& substitutions)
    -> Result<std::vector<std::string>> {
  auto out = std::vector<std::string>{};
  out.reserve(template_argv.size());
  for (const auto& part : template_argv) {
    auto expanded = std::string{};
    std::size_t pos = 0;
    while (pos < part.size()) {
      const auto open = part.find('{', pos);
      if (open == std::string::npos) {
        expanded.append(part.substr(pos));
        break;
      }
      expanded.append(part.substr(pos, open - pos));
      const auto close = part.find('}', open + 1);
      if (close == std::string::npos) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unterminated argv placeholder in " + part));
      }
      const auto key = part.substr(open + 1, close - open - 1);
      const auto found = substitutions.find(std::string{key});
      if (found == substitutions.end()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unknown argv placeholder {" + key + "}"));
      }
      expanded += found->second;
      pos = close + 1;
    }
    out.push_back(std::move(expanded));
  }
  return out;
}

}  // namespace cms::judge::nsjail
