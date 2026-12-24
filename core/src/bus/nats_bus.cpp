#include <cms/bus/nats_bus.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <cms/obs/observability.hpp>

namespace cms::bus {
namespace {

struct JsonNode {
  using Array = std::vector<JsonNode>;
  using Object = std::map<std::string, JsonNode, std::less<>>;
  std::variant<std::monostate, bool, std::int64_t, std::string, Array, Object> data;
};

class JsonParser {
 public:
  explicit JsonParser(std::string_view input) : input_(input) {}

  [[nodiscard]] auto parse() -> Result<JsonNode> {
    auto node = parse_value();
    if (!node) {
      return std::unexpected(node.error());
    }
    skip_ws();
    if (pos_ != input_.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unexpected trailing content in streams.json"));
    }
    return node;
  }

 private:
  void skip_ws() noexcept {
    while (pos_ < input_.size()) {
      const char ch = input_[pos_];
      if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  auto consume(char expected) noexcept -> bool {
    if (pos_ < input_.size() && input_[pos_] == expected) {
      ++pos_;
      return true;
    }
    return false;
  }

  auto consume_literal(std::string_view lit) noexcept -> bool {
    if (input_.substr(pos_).starts_with(lit)) {
      pos_ += lit.size();
      return true;
    }
    return false;
  }

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (!consume('"')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON string"));
    }
    std::string out;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (static_cast<unsigned char>(ch) < 0x20U) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "control character in JSON string"));
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "truncated escape in JSON string"));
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
        default:
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "unsupported escape in streams.json"));
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON string"));
  }

  [[nodiscard]] auto parse_int64() -> Result<std::int64_t> {
    const std::size_t start = pos_;
    if (pos_ < input_.size() && input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid JSON number"));
    }
    while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
      ++pos_;
    }
    std::int64_t value = 0;
    const auto slice = input_.substr(start, pos_ - start);
    const auto [ptr, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), value);
    if (ec != std::errc{} || ptr != slice.data() + slice.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "JSON integer out of range in streams.json"));
    }
    return value;
  }

  [[nodiscard]] auto parse_array() -> Result<JsonNode::Array> {
    if (!consume('[')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON array"));
    }
    JsonNode::Array arr;
    skip_ws();
    if (consume(']')) {
      return arr;
    }
    for (;;) {
      auto value = parse_value();
      if (!value) {
        return std::unexpected(value.error());
      }
      arr.push_back(std::move(*value));
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume(']')) {
        return arr;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or ']' in JSON array"));
    }
  }

  [[nodiscard]] auto parse_object() -> Result<JsonNode::Object> {
    if (!consume('{')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON object"));
    }
    JsonNode::Object obj;
    skip_ws();
    if (consume('}')) {
      return obj;
    }
    for (;;) {
      skip_ws();
      auto key = parse_string();
      if (!key) {
        return std::unexpected(key.error());
      }
      skip_ws();
      if (!consume(':')) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "expected ':' in JSON object"));
      }
      auto value = parse_value();
      if (!value) {
        return std::unexpected(value.error());
      }
      obj.insert_or_assign(std::move(*key), std::move(*value));
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume('}')) {
        return obj;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or '}' in JSON object"));
    }
  }

  [[nodiscard]] auto parse_value() -> Result<JsonNode> {
    skip_ws();
    if (pos_ >= input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "unexpected end of JSON"));
    }
    const char ch = input_[pos_];
    if (ch == '{') {
      auto obj = parse_object();
      if (!obj) {
        return std::unexpected(obj.error());
      }
      return JsonNode{std::move(*obj)};
    }
    if (ch == '[') {
      auto arr = parse_array();
      if (!arr) {
        return std::unexpected(arr.error());
      }
      return JsonNode{std::move(*arr)};
    }
    if (ch == '"') {
      auto str = parse_string();
      if (!str) {
        return std::unexpected(str.error());
      }
      return JsonNode{std::move(*str)};
    }
    if (consume_literal("true")) {
      return JsonNode{true};
    }
    if (consume_literal("false")) {
      return JsonNode{false};
    }
    if (consume_literal("null")) {
      return JsonNode{std::monostate{}};
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      auto num = parse_int64();
      if (!num) {
        return std::unexpected(num.error());
      }
      return JsonNode{*num};
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid JSON token in streams.json"));
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto get_opt_string(const JsonNode::Object& obj, std::string_view key) -> std::string {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return {};
  }
  const auto* str = std::get_if<std::string>(&it->second.data);
  return str == nullptr ? std::string{} : *str;
}

auto get_string_array(const JsonNode::Object& obj, std::string_view key)
    -> Result<std::vector<std::string>> {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "missing required array field: " + std::string{key}));
  }
  const auto* arr = std::get_if<JsonNode::Array>(&it->second.data);
  if (arr == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "field must be an array: " + std::string{key}));
  }
  std::vector<std::string> out;
  out.reserve(arr->size());
  for (const auto& item : *arr) {
    const auto* str = std::get_if<std::string>(&item.data);
    if (str == nullptr || str->empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "array entries must be non-empty strings: " +
                                             std::string{key}));
    }
    out.push_back(*str);
  }
  return out;
}

auto find_header(std::span<const std::pair<std::string, std::string>> headers,
                 std::string_view name) -> std::string_view {
  for (const auto& [key, value] : headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

}  // namespace

auto parse_streams_manifest(std::string_view json_text) -> Result<StreamsManifest> {
  JsonParser parser{json_text};
  auto root = parser.parse();
  if (!root) {
    return std::unexpected(root.error());
  }
  const auto* root_obj = std::get_if<JsonNode::Object>(&root->data);
  if (root_obj == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams.json root must be a JSON object"));
  }

  StreamsManifest manifest;
  if (const auto it = root_obj->find("schema_version"); it != root_obj->end()) {
    const auto* ver = std::get_if<std::int64_t>(&it->second.data);
    if (ver != nullptr && *ver > 0 && *ver <= std::numeric_limits<std::int32_t>::max()) {
      manifest.schema_version = static_cast<std::int32_t>(*ver);
    }
  }
  if (manifest.schema_version <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams.json missing valid schema_version"));
  }

  const auto wf_it = root_obj->find("wire_framing");
  if (wf_it == root_obj->end()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams.json missing wire_framing"));
  }
  const auto* wf_obj = std::get_if<JsonNode::Object>(&wf_it->second.data);
  if (wf_obj == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "wire_framing must be a JSON object"));
  }
  auto req_headers = get_string_array(*wf_obj, "required_headers");
  if (!req_headers) {
    return std::unexpected(req_headers.error());
  }
  manifest.required_headers = std::move(*req_headers);

  constexpr std::array<std::string_view, 4> MANDATORY_HEADERS{
      HEADER_MSG_ID, HEADER_TRACEPARENT, HEADER_REQUEST_ID, HEADER_PROTO_TYPE};
  for (const auto needed : MANDATORY_HEADERS) {
    if (std::find(manifest.required_headers.begin(), manifest.required_headers.end(), needed) ==
        manifest.required_headers.end()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "streams.json missing required header: " +
                                             std::string{needed}));
    }
  }

  const auto streams_it = root_obj->find("streams");
  if (streams_it == root_obj->end()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams.json missing streams array"));
  }
  const auto* streams_arr = std::get_if<JsonNode::Array>(&streams_it->second.data);
  if (streams_arr == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams must be a JSON array"));
  }
  if (streams_arr->size() != EXPECTED_STREAM_COUNT) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "streams.json must define exactly 7 streams, found " +
                                           std::to_string(streams_arr->size())));
  }

  std::set<std::string> seen_names;
  for (const auto& entry : *streams_arr) {
    const auto* obj = std::get_if<JsonNode::Object>(&entry.data);
    if (obj == nullptr) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "each stream entry must be a JSON object"));
    }
    StreamSpec spec;
    spec.name = get_opt_string(*obj, "name");
    if (spec.name.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "stream entry missing name"));
    }
    if (!seen_names.insert(spec.name).second) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "duplicate stream name: " + spec.name));
    }
    auto subjects = get_string_array(*obj, "subjects");
    if (!subjects || subjects->empty()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "stream must declare non-empty subjects: " + spec.name));
    }
    spec.subjects = std::move(*subjects);

    auto proto_types = get_string_array(*obj, "payload_proto_types");
    if (!proto_types || proto_types->empty()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "stream must declare non-empty payload_proto_types: " + spec.name));
    }
    spec.payload_proto_types = std::move(*proto_types);

    spec.retention = get_opt_string(*obj, "retention");
    if (spec.retention != "limits" && spec.retention != "workqueue" &&
        spec.retention != "interest") {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "invalid stream retention policy: " + spec.name));
    }
    spec.discard = get_opt_string(*obj, "discard");
    if (spec.discard != "new" && spec.discard != "old") {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "invalid stream discard policy: " + spec.name));
    }

    const auto rollup_it = obj->find("allow_rollup_hdrs");
    if (rollup_it == obj->end()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "stream missing allow_rollup_hdrs: " + spec.name));
    }
    const auto* rollup = std::get_if<bool>(&rollup_it->second.data);
    if (rollup == nullptr || *rollup) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "allow_rollup_hdrs must be false on stream: " + spec.name));
    }
    spec.allow_rollup_hdrs = false;

    if (spec.retention == "workqueue" && spec.discard != "new") {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "workqueue stream must use discard 'new': " + spec.name));
    }

    const auto consumer_it = obj->find("consumer_defaults");
    if (consumer_it == obj->end()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "stream missing consumer_defaults: " + spec.name));
    }
    const auto* consumer_obj = std::get_if<JsonNode::Object>(&consumer_it->second.data);
    if (consumer_obj == nullptr) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "consumer_defaults must be an object: " + spec.name));
    }

    spec.consumer_defaults.durable_name = get_opt_string(*consumer_obj, "durable_name");
    if (spec.consumer_defaults.durable_name.empty()) {
      spec.consumer_defaults.durable_name = get_opt_string(*consumer_obj, "durable_name_template");
    }
    spec.consumer_defaults.ack_policy = get_opt_string(*consumer_obj, "ack_policy");
    spec.consumer_defaults.filter_subject = get_opt_string(*consumer_obj, "filter_subject");
    spec.consumer_defaults.dlq_subject = get_opt_string(*consumer_obj, "dlq_subject");

    if (const auto it = consumer_obj->find("ack_wait_ns"); it != consumer_obj->end()) {
      if (const auto* val = std::get_if<std::int64_t>(&it->second.data); val != nullptr) {
        spec.consumer_defaults.ack_wait_ns = *val;
      }
    }
    bool has_heartbeat = false;
    if (const auto it = consumer_obj->find("in_progress_heartbeat_ns");
        it != consumer_obj->end()) {
      const auto* val = std::get_if<std::int64_t>(&it->second.data);
      if (val == nullptr || *val <= 0) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "in_progress_heartbeat_ns must be a positive integer: " + spec.name));
      }
      spec.consumer_defaults.in_progress_heartbeat_ns = *val;
      has_heartbeat = true;
    }
    if (const auto it = consumer_obj->find("max_deliver"); it != consumer_obj->end()) {
      const auto* val = std::get_if<std::int64_t>(&it->second.data);
      if (val == nullptr || *val <= 0 || *val > std::numeric_limits<std::int32_t>::max()) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "max_deliver must fit in positive int32: " + spec.name));
      }
      spec.consumer_defaults.max_deliver = static_cast<std::int32_t>(*val);
    }
    if (const auto it = consumer_obj->find("max_ack_pending"); it != consumer_obj->end()) {
      const auto* val = std::get_if<std::int64_t>(&it->second.data);
      if (val == nullptr || *val < 0 || *val > std::numeric_limits<std::int32_t>::max()) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "max_ack_pending must fit in non-negative int32: " + spec.name));
      }
      spec.consumer_defaults.max_ack_pending = static_cast<std::int32_t>(*val);
    }

    if (spec.consumer_defaults.ack_wait_ns <= 0 || spec.consumer_defaults.max_deliver <= 0) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "stream consumer_defaults must specify positive ack_wait_ns and max_deliver: " +
              spec.name));
    }
    if (has_heartbeat &&
        spec.consumer_defaults.in_progress_heartbeat_ns > spec.consumer_defaults.ack_wait_ns / 3) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "in_progress_heartbeat_ns must be <= ack_wait_ns / 3: " + spec.name));
    }

    manifest.streams.push_back(std::move(spec));
  }

  return manifest;
}

auto load_streams_manifest(std::string_view path) -> Result<StreamsManifest> {
  if (path.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "streams manifest path must be non-empty"));
  }
  std::ifstream input{std::string{path}};
  if (!input.is_open()) {
    return std::unexpected(
        Error::make(ErrorCode::not_found, "failed to open streams manifest: " + std::string{path}));
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return parse_streams_manifest(buffer.str());
}

auto build_wire_headers(const MessageHeaders& headers)
    -> Result<std::vector<std::pair<std::string, std::string>>> {
  std::string errors;
  auto require = [&errors](std::string_view name, std::string_view value) {
    if (value.empty()) {
      if (!errors.empty()) {
        errors.append("; ");
      }
      errors.append(name);
      errors.append(" is missing");
    }
  };
  require(HEADER_MSG_ID, headers.msg_id);
  require(HEADER_TRACEPARENT, headers.traceparent);
  require(HEADER_REQUEST_ID, headers.request_id);
  require(HEADER_PROTO_TYPE, headers.proto_type);
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid NATS wire headers: " + errors));
  }
  const auto parsed_trace = cms::obs::parse_traceparent(headers.traceparent);
  if (!parsed_trace) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "invalid traceparent header: " +
                                           parsed_trace.error().message));
  }
  return std::vector<std::pair<std::string, std::string>>{
      {std::string{HEADER_MSG_ID}, headers.msg_id},
      {std::string{HEADER_TRACEPARENT}, headers.traceparent},
      {std::string{HEADER_REQUEST_ID}, headers.request_id},
      {std::string{HEADER_PROTO_TYPE}, headers.proto_type},
  };
}

auto validate_wire_headers(std::span<const std::pair<std::string, std::string>> headers)
    -> Result<MessageHeaders> {
  MessageHeaders out{
      .msg_id = std::string{find_header(headers, HEADER_MSG_ID)},
      .traceparent = std::string{find_header(headers, HEADER_TRACEPARENT)},
      .request_id = std::string{find_header(headers, HEADER_REQUEST_ID)},
      .proto_type = std::string{find_header(headers, HEADER_PROTO_TYPE)},
  };
  const auto built = build_wire_headers(out);
  if (!built) {
    return std::unexpected(built.error());
  }
  return out;
}

auto heartbeat_interval_ns(std::int64_t ack_wait_ns) -> Result<std::int64_t> {
  if (ack_wait_ns < 3) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "ack_wait_ns must be >= 3 nanoseconds"));
  }
  return ack_wait_ns / 3;
}

auto dlq_subject_for_stream(std::string_view stream_name) -> Result<std::string> {
  if (stream_name.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "stream_name must be non-empty"));
  }
  std::string suffix;
  suffix.reserve(stream_name.size());
  for (const char ch : stream_name) {
    if (ch == '_') {
      suffix.push_back('.');
    } else if (std::isalnum(static_cast<unsigned char>(ch)) != 0) {
      suffix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    } else {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "stream_name contains invalid characters"));
    }
  }
  if (suffix.starts_with("cms.")) {
    suffix.erase(0, 4);
  }
  if (suffix.empty() || suffix.front() == '.' || suffix.back() == '.') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "stream_name cannot form a valid DLQ subject"));
  }
  return std::string{DLQ_SUBJECT_PREFIX} + suffix;
}

auto compute_backoff_ms(std::int32_t attempts, const RelayPolicy& policy) noexcept
    -> std::int64_t {
  if (policy.base_backoff_ms <= 0 || policy.max_backoff_ms <= 0) {
    return 0;
  }
  const std::int64_t cap = std::max(policy.base_backoff_ms, policy.max_backoff_ms);
  std::int64_t delay = policy.base_backoff_ms;
  const std::int32_t shifts = attempts <= 1 ? 0 : (attempts - 1);
  for (std::int32_t i = 0; i < shifts; ++i) {
    if (delay > cap / 2) {
      return cap;
    }
    delay *= 2;
  }
  return std::min(delay, cap);
}

OutboxRelay::OutboxRelay(BusPublisher& publisher, RelayPolicy policy)
    : publisher_(publisher), policy_(policy) {}

auto OutboxRelay::process_one(OutboxEntry& entry, std::int64_t now_epoch_ms)
    -> Result<RelayOutcome> {
  if (policy_.max_deliver <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "relay max_deliver must be >= 1"));
  }
  if (entry.published || entry.dead_lettered || now_epoch_ms < entry.next_attempt_epoch_ms) {
    return RelayOutcome::skipped;
  }
  if (entry.subject.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox entry subject is missing"));
  }

  const auto headers = build_wire_headers(MessageHeaders{
      .msg_id = entry.id,
      .traceparent = entry.traceparent,
      .request_id = entry.request_id,
      .proto_type = entry.proto_type,
  });
  if (!headers) {
    return std::unexpected(headers.error());
  }

  const auto published = publisher_.publish(entry.subject, *headers, entry.payload);
  if (published) {
    entry.published = true;
    entry.last_error.clear();
    return RelayOutcome::published;
  }

  entry.attempts += 1;
  entry.last_error = published.error().message;

  if (entry.attempts >= policy_.max_deliver) {
    const auto dlq_subject = dlq_subject_for_stream(entry.stream_name);
    if (!dlq_subject) {
      return std::unexpected(dlq_subject.error());
    }
    const auto dlq_headers = build_wire_headers(MessageHeaders{
        .msg_id = "dlq:" + entry.id,
        .traceparent = entry.traceparent,
        .request_id = entry.request_id,
        .proto_type = std::string{DLQ_PROTO_TYPE},
    });
    if (!dlq_headers) {
      return std::unexpected(dlq_headers.error());
    }
    const auto dlq_result = publisher_.publish(*dlq_subject, *dlq_headers, entry.payload);
    if (dlq_result) {
      entry.dead_lettered = true;
      return RelayOutcome::dead_lettered;
    }
    entry.last_error = dlq_result.error().message;
    const auto backoff = compute_backoff_ms(entry.attempts, policy_);
    entry.next_attempt_epoch_ms = now_epoch_ms > std::numeric_limits<std::int64_t>::max() - backoff
                                      ? std::numeric_limits<std::int64_t>::max()
                                      : now_epoch_ms + backoff;
    return RelayOutcome::dlq_failed;
  }

  const auto backoff = compute_backoff_ms(entry.attempts, policy_);
  entry.next_attempt_epoch_ms = now_epoch_ms > std::numeric_limits<std::int64_t>::max() - backoff
                                    ? std::numeric_limits<std::int64_t>::max()
                                    : now_epoch_ms + backoff;
  return RelayOutcome::retry_scheduled;
}

}  // namespace cms::bus
