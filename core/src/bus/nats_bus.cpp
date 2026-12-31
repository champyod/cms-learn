#include <cms/bus/nats_bus.hpp>

#include <algorithm>
#include <array>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <optional>
#include <poll.h>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

#if defined(CMS_HAVE_NATSC) && CMS_HAVE_NATSC
#include <nats/nats.h>
#else
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#include <sodium.h>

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
                                       "streams.json must define exactly 5 streams, found " +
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

auto OutboxRelay::relay_batch(const OutboxStoreAdapter& store, std::int32_t batch_size)
    -> Result<OutboxBatchReport> {
  if (batch_size <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox relay batch_size must be >= 1"));
  }
  if (!store.claim_due || !store.mark_published || !store.record_failure) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox store adapter callbacks must be set"));
  }
  auto claimed = store.claim_due(batch_size);
  if (!claimed) {
    return std::unexpected(claimed.error());
  }
  OutboxBatchReport report{.claimed = claimed->size(), .published = 0, .failed = 0};
  for (const auto& entry : *claimed) {
    if (entry.subject.empty()) {
      const auto backoff = compute_backoff_ms(entry.attempts + 1, policy_);
      if (auto rec = store.record_failure(entry.id, backoff, "outbox entry subject is missing");
          !rec) {
        return std::unexpected(rec.error());
      }
      report.failed += 1;
      continue;
    }
    const auto headers = build_wire_headers(MessageHeaders{
        .msg_id = entry.id,
        .traceparent = entry.traceparent,
        .request_id = entry.request_id,
        .proto_type = entry.proto_type,
    });
    if (!headers) {
      const auto backoff = compute_backoff_ms(entry.attempts + 1, policy_);
      if (auto rec = store.record_failure(entry.id, backoff, headers.error().message); !rec) {
        return std::unexpected(rec.error());
      }
      report.failed += 1;
      continue;
    }
    // Mark published_at only after the publisher confirms JetStream PubAck persistence.
    const auto published = publisher_.publish(entry.subject, *headers, entry.payload);
    if (published) {
      if (auto marked = store.mark_published(entry.id); !marked) {
        return std::unexpected(marked.error());
      }
      report.published += 1;
    } else {
      const auto backoff = compute_backoff_ms(entry.attempts + 1, policy_);
      if (auto rec = store.record_failure(entry.id, backoff, published.error().message); !rec) {
        return std::unexpected(rec.error());
      }
      report.failed += 1;
    }
  }
  return report;
}

namespace {

auto has_crlf_or_nul(std::string_view value) noexcept -> bool {
  for (const char ch : value) {
    if (ch == '\r' || ch == '\n' || ch == '\0') {
      return true;
    }
  }
  return false;
}

auto is_valid_deliver_policy(std::string_view policy) noexcept -> bool {
  return policy == "all" || policy == "last" || policy == "new" ||
         policy == "by_start_sequence" || policy == "by_start_time" ||
         policy == "last_per_subject";
}

#if !defined(CMS_HAVE_NATSC) || !CMS_HAVE_NATSC
auto json_escape(std::string_view value) -> std::string {
  std::string out;
  out.reserve(value.size() + 2);
  out.push_back('"');
  for (const char ch : value) {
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
        out.push_back(ch);
        break;
    }
  }
  out.push_back('"');
  return out;
}
#endif

auto read_secret_env(std::string_view env_name) -> Result<std::optional<std::string>> {
  if (env_name.empty()) {
    return std::optional<std::string>{std::nullopt};
  }
  const std::string key{env_name};
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "required NATS secret env var is unset or empty: " + key));
  }
  return std::optional<std::string>{std::string{raw}};
}

auto make_random_hex(std::size_t bytes) -> Result<std::string> {
  constexpr std::array<char, 16> HEX{'0', '1', '2', '3', '4', '5', '6', '7',
                                     '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  if (sodium_init() < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  std::vector<unsigned char> raw(bytes, 0);
  randombytes_buf(raw.data(), raw.size());
  std::string out;
  out.reserve(bytes * 2);
  for (const unsigned char byte : raw) {
    const auto val = static_cast<unsigned int>(byte);
    out.push_back(HEX[(val >> 4U) & 0x0FU]);
    out.push_back(HEX[val & 0x0FU]);
  }
  return out;
}

auto find_header_copy(const std::vector<std::pair<std::string, std::string>>& headers,
                      std::string_view name) -> std::string {
  for (const auto& [key, value] : headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

}  // namespace

auto validate_nats_client_config(const NatsClientConfig& config) -> Result<void> {
  std::string errors;
  auto add = [&errors](std::string_view msg) {
    if (!errors.empty()) {
      errors.append("; ");
    }
    errors.append(msg);
  };
  if (config.host.empty() || has_crlf_or_nul(config.host)) {
    add("host is missing or invalid");
  }
  if (config.port == 0) {
    add("port must be in [1, 65535]");
  }
  if (config.require_tls && !config.tls_enabled) {
    add("tls_enabled must be true when require_tls is set");
  }
  if (config.tls_enabled && config.tls_ca_file.empty()) {
    add("tls_ca_file is required when tls_enabled is true");
  }
  if (config.tls_cert_file.empty() != config.tls_key_file.empty()) {
    add("tls_cert_file and tls_key_file must both be set or both empty");
  }
  if (config.connect_timeout_ms <= 0) {
    add("connect_timeout_ms must be >= 1");
  }
  if (config.request_timeout_ms <= 0) {
    add("request_timeout_ms must be >= 1");
  }
  if (config.reconnect_delay_ms < 0) {
    add("reconnect_delay_ms must be >= 0");
  }
  if (!config.password_env_name.empty() && config.user.empty()) {
    add("user is required when password_env_name is set");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid NATS client config: " + errors));
  }
  return {};
}

auto parse_jetstream_puback(std::string_view json_text) -> Result<PubAck> {
  if (json_text.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "empty JetStream PubAck response"));
  }
  JsonParser parser{json_text};
  auto root = parser.parse();
  if (!root) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "malformed JetStream PubAck JSON"));
  }
  const auto* obj = std::get_if<JsonNode::Object>(&root->data);
  if (obj == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "JetStream PubAck must be a JSON object"));
  }
  if (const auto err_it = obj->find("error"); err_it != obj->end()) {
    std::string desc = "JetStream publish rejected";
    std::int64_t code = 0;
    if (const auto* err_obj = std::get_if<JsonNode::Object>(&err_it->second.data);
        err_obj != nullptr) {
      if (const auto desc_it = err_obj->find("description"); desc_it != err_obj->end()) {
        if (const auto* str = std::get_if<std::string>(&desc_it->second.data); str != nullptr) {
          desc = *str;
        }
      }
      if (const auto code_it = err_obj->find("code"); code_it != err_obj->end()) {
        if (const auto* num = std::get_if<std::int64_t>(&code_it->second.data); num != nullptr) {
          code = *num;
        }
      }
    }
    const auto err_code = (code == 400 || code == 404) ? ErrorCode::invalid_argument
                                                       : ErrorCode::unavailable;
    return std::unexpected(Error::make(err_code, "JetStream error: " + desc));
  }
  const auto stream_it = obj->find("stream");
  const auto seq_it = obj->find("seq");
  if (stream_it == obj->end() || seq_it == obj->end()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "JetStream PubAck missing stream or seq"));
  }
  const auto* stream = std::get_if<std::string>(&stream_it->second.data);
  const auto* seq = std::get_if<std::int64_t>(&seq_it->second.data);
  if (stream == nullptr || stream->empty() || seq == nullptr || *seq <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "JetStream PubAck has invalid stream or seq"));
  }
  PubAck ack{.stream = *stream, .seq = static_cast<std::uint64_t>(*seq), .duplicate = false,
             .domain = {}};
  if (const auto dup_it = obj->find("duplicate"); dup_it != obj->end()) {
    if (const auto* dup = std::get_if<bool>(&dup_it->second.data); dup != nullptr) {
      ack.duplicate = *dup;
    }
  }
  if (const auto dom_it = obj->find("domain"); dom_it != obj->end()) {
    if (const auto* dom = std::get_if<std::string>(&dom_it->second.data); dom != nullptr) {
      ack.domain = *dom;
    }
  }
  return ack;
}

auto parse_delivery_count(std::string_view reply_subject) noexcept -> std::int32_t {
  constexpr std::string_view PREFIX = "$JS.ACK.";
  if (!reply_subject.starts_with(PREFIX)) {
    return 1;
  }
  auto rest = reply_subject.substr(PREFIX.size());
  for (int idx = 0;; ++idx) {
    const auto dot = rest.find('.');
    const auto token = dot == std::string_view::npos ? rest : rest.substr(0, dot);
    if (idx == 2) {
      std::int32_t delivered = 0;
      const auto [ptr, ec] =
          std::from_chars(token.data(), token.data() + token.size(), delivered);
      if (ec != std::errc{} || ptr != token.data() + token.size() || delivered <= 0) {
        return 1;
      }
      return delivered;
    }
    if (dot == std::string_view::npos) {
      return 1;
    }
    rest = rest.substr(dot + 1);
  }
}

#if defined(CMS_HAVE_NATSC) && CMS_HAVE_NATSC

struct NatsJetStreamClient::Impl {
  explicit Impl(NatsClientConfig cfg) : config(std::move(cfg)) {}
  ~Impl() { close_locked(); }

  void close_locked() noexcept {
    if (js != nullptr) {
      jsCtx_Destroy(js);
      js = nullptr;
    }
    if (conn != nullptr) {
      natsConnection_Destroy(conn);
      conn = nullptr;
    }
  }

  auto ensure_connected_locked() -> Result<void> {
    if (conn != nullptr && js != nullptr && !natsConnection_IsClosed(conn)) {
      return {};
    }
    close_locked();
    if (auto valid = validate_nats_client_config(config); !valid) {
      return std::unexpected(valid.error());
    }
    auto password = read_secret_env(config.password_env_name);
    if (!password) {
      return std::unexpected(password.error());
    }
    auto token = read_secret_env(config.token_env_name);
    if (!token) {
      return std::unexpected(token.error());
    }
    natsOptions* opts = nullptr;
    natsStatus st = natsOptions_Create(&opts);
    if (st != NATS_OK || opts == nullptr) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "natsOptions_Create failed"));
    }
    auto destroy_opts = [opts]() { natsOptions_Destroy(opts); };
    const std::string scheme = config.tls_enabled ? "tls://" : "nats://";
    const std::string url = scheme + config.host + ":" + std::to_string(config.port);
    st = natsOptions_SetURL(opts, url.c_str());
    if (st == NATS_OK) {
      st = natsOptions_SetTimeout(opts, config.connect_timeout_ms);
    }
    if (st == NATS_OK && !config.client_name.empty()) {
      st = natsOptions_SetName(opts, config.client_name.c_str());
    }
    if (st == NATS_OK && config.tls_enabled) {
      st = natsOptions_SetSecure(opts, true);
      if (st == NATS_OK) {
        st = natsOptions_LoadCATrustedCertificates(opts, config.tls_ca_file.c_str());
      }
      if (st == NATS_OK && !config.tls_cert_file.empty()) {
        st = natsOptions_LoadCertificatesChain(opts, config.tls_cert_file.c_str(),
                                               config.tls_key_file.c_str());
      }
      const std::string& host_name =
          config.tls_server_name.empty() ? config.host : config.tls_server_name;
      if (st == NATS_OK) {
        st = natsOptions_SetExpectedHostname(opts, host_name.c_str());
      }
    }
    if (st == NATS_OK && password->has_value()) {
      st = natsOptions_SetUserInfo(opts, config.user.c_str(), (*password)->c_str());
    }
    if (st == NATS_OK && token->has_value()) {
      st = natsOptions_SetToken(opts, (*token)->c_str());
    }
    if (st != NATS_OK) {
      destroy_opts();
      return std::unexpected(
          Error::make(ErrorCode::unavailable,
                      std::string{"failed to configure NATS options: "} + natsStatus_GetText(st)));
    }
    st = natsConnection_Connect(&conn, opts);
    destroy_opts();
    if (st != NATS_OK) {
      close_locked();
      return std::unexpected(
          Error::make(ErrorCode::unavailable,
                      std::string{"NATS connect failed: "} + natsStatus_GetText(st)));
    }
    jsOptions js_opts{};
    jsOptions_Init(&js_opts);
    js_opts.Wait = config.request_timeout_ms;
    st = natsConnection_JetStream(&js, conn, &js_opts);
    if (st != NATS_OK) {
      close_locked();
      return std::unexpected(
          Error::make(ErrorCode::unavailable,
                      std::string{"JetStream init failed: "} + natsStatus_GetText(st)));
    }
    return {};
  }

  NatsClientConfig config;
  std::mutex mutex;
  natsConnection* conn{nullptr};
  jsCtx* js{nullptr};
  std::map<std::string, std::string> pending_acks;
};

auto NatsJetStreamClient::backend_name() noexcept -> std::string_view { return "nats.c"; }

NatsJetStreamClient::NatsJetStreamClient(NatsClientConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

NatsJetStreamClient::~NatsJetStreamClient() { close(); }

void NatsJetStreamClient::close() noexcept {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  impl_->close_locked();
}

auto NatsJetStreamClient::publish(std::string_view subject,
                                  std::span<const std::pair<std::string, std::string>> headers,
                                  std::span<const std::uint8_t> payload) -> Result<void> {
  auto ack = publish_with_ack(subject, headers, payload);
  if (!ack) {
    return std::unexpected(ack.error());
  }
  return {};
}

auto NatsJetStreamClient::publish_with_ack(
    std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
    std::span<const std::uint8_t> payload) -> Result<PubAck> {
  if (subject.empty() || has_crlf_or_nul(subject)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid NATS subject"));
  }
  auto valid_headers = validate_wire_headers(headers);
  if (!valid_headers) {
    return std::unexpected(valid_headers.error());
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  natsMsg* msg = nullptr;
  const std::string subj{subject};
  natsStatus st = natsMsg_Create(&msg, subj.c_str(), nullptr,
                                 reinterpret_cast<const char*>(payload.data()),
                                 static_cast<int>(payload.size()));
  if (st != NATS_OK || msg == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "natsMsg_Create failed"));
  }
  for (const auto& [key, val] : headers) {
    st = natsMsgHeader_Set(msg, key.c_str(), val.c_str());
    if (st != NATS_OK) {
      natsMsg_Destroy(msg);
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "natsMsgHeader_Set failed"));
    }
  }
  jsPubAck* pa = nullptr;
  jsErrCode jerr = static_cast<jsErrCode>(0);
  st = js_PublishMsg(&pa, impl_->js, msg, nullptr, &jerr);
  natsMsg_Destroy(msg);
  if (st != NATS_OK || pa == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    std::string{"JetStream publish failed: "} + natsStatus_GetText(st)));
  }
  PubAck out{
      .stream = pa->Stream == nullptr ? std::string{} : std::string{pa->Stream},
      .seq = pa->Sequence,
      .duplicate = pa->Duplicate,
      .domain = pa->Domain == nullptr ? std::string{} : std::string{pa->Domain},
  };
  jsPubAck_Destroy(pa);
  if (out.stream.empty() || out.seq == 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "invalid JetStream PubAck"));
  }
  return out;
}

auto NatsJetStreamClient::ensure_consumer(const PullConsumerOptions& options) -> Result<void> {
  if (!is_valid_deliver_policy(options.deliver_policy)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid JetStream deliver_policy"));
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  jsConsumerConfig cfg{};
  jsConsumerConfig_Init(&cfg);
  cfg.Durable = options.durable.c_str();
  cfg.FilterSubject = options.filter_subject.c_str();
  cfg.AckPolicy = js_AckExplicit;
  cfg.AckWait = options.ack_wait_ns;
  cfg.MaxDeliver = options.max_deliver;
  if (options.deliver_policy == "last") {
    cfg.DeliverPolicy = jsDeliverLast;
  } else if (options.deliver_policy == "new") {
    cfg.DeliverPolicy = jsDeliverNew;
  } else if (options.deliver_policy == "by_start_sequence") {
    cfg.DeliverPolicy = jsDeliverByStartSequence;
  } else if (options.deliver_policy == "by_start_time") {
    cfg.DeliverPolicy = jsDeliverByStartTime;
  } else if (options.deliver_policy == "last_per_subject") {
    cfg.DeliverPolicy = jsDeliverLastPerSubject;
  } else {
    cfg.DeliverPolicy = jsDeliverAll;
  }
  if (options.opt_start_seq > 0) {
    cfg.OptStartSeq = options.opt_start_seq;
  }
  jsConsumerInfo* info = nullptr;
  jsErrCode jerr = static_cast<jsErrCode>(0);
  const natsStatus st = js_AddConsumer(&info, impl_->js, options.stream.c_str(), &cfg, nullptr, &jerr);
  if (info != nullptr) {
    jsConsumerInfo_Destroy(info);
  }
  if (st != NATS_OK) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    std::string{"JetStream add consumer failed: "} + natsStatus_GetText(st)));
  }
  return {};
}

auto NatsJetStreamClient::pull_batch(const PullConsumerOptions& options)
    -> Result<std::vector<NatsMessage>> {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  natsSubscription* sub = nullptr;
  jsSubOptions sub_opts{};
  jsSubOptions_Init(&sub_opts);
  sub_opts.Stream = options.stream.c_str();
  sub_opts.Consumer = options.durable.c_str();
  jsErrCode jerr = static_cast<jsErrCode>(0);
  natsStatus st = js_PullSubscribe(&sub, impl_->js, options.filter_subject.c_str(),
                                   options.durable.c_str(), nullptr, &sub_opts, &jerr);
  if (st != NATS_OK || sub == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    std::string{"JetStream pull subscribe failed: "} + natsStatus_GetText(st)));
  }
  natsMsgList list{};
  st = natsSubscription_Fetch(&list, sub, options.batch_size, options.pull_expires_ms, nullptr);
  std::vector<NatsMessage> out;
  if (st == NATS_OK) {
    out.reserve(static_cast<std::size_t>(list.Count));
    for (int i = 0; i < list.Count; ++i) {
      natsMsg* m = list.Msgs[i];
      NatsMessage entry;
      entry.subject = natsMsg_GetSubject(m) == nullptr ? std::string{} : natsMsg_GetSubject(m);
      entry.reply_subject = natsMsg_GetReply(m) == nullptr ? std::string{} : natsMsg_GetReply(m);
      entry.delivery_count = parse_delivery_count(entry.reply_subject);
      const char* data = natsMsg_GetData(m);
      const int len = natsMsg_GetDataLength(m);
      if (data != nullptr && len > 0) {
        entry.payload.assign(reinterpret_cast<const std::uint8_t*>(data),
                             reinterpret_cast<const std::uint8_t*>(data) + len);
      }
      const char** keys = nullptr;
      int key_count = 0;
      if (natsMsgHeader_Keys(m, &keys, &key_count) == NATS_OK) {
        for (int k = 0; k < key_count; ++k) {
          const char* val = nullptr;
          if (natsMsgHeader_Get(m, keys[k], &val) == NATS_OK && val != nullptr) {
            entry.headers.emplace_back(keys[k], val);
          }
        }
        std::free(keys);
      }
      out.push_back(std::move(entry));
    }
    natsMsgList_Destroy(&list);
  }
  natsSubscription_Destroy(sub);
  if (st != NATS_OK && st != NATS_TIMEOUT) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable,
                    std::string{"JetStream pull fetch failed: "} + natsStatus_GetText(st)));
  }
  return out;
}

auto NatsJetStreamClient::ack(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply{reply_subject};
  const natsStatus st = natsConnection_PublishString(impl_->conn, reply.c_str(), "+ACK");
  if (st != NATS_OK) {
    return std::unexpected(Error::make(ErrorCode::unavailable, natsStatus_GetText(st)));
  }
  return {};
}

auto NatsJetStreamClient::nak(std::string_view reply_subject, std::chrono::milliseconds delay)
    -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply{reply_subject};
  const std::string body =
      delay.count() > 0
          ? "-NAK {\"delay\":" + std::to_string(delay.count() * 1'000'000LL) + "}"
          : "-NAK";
  const natsStatus st = natsConnection_PublishString(impl_->conn, reply.c_str(), body.c_str());
  if (st != NATS_OK) {
    return std::unexpected(Error::make(ErrorCode::unavailable, natsStatus_GetText(st)));
  }
  return {};
}

auto NatsJetStreamClient::in_progress(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply{reply_subject};
  const natsStatus st = natsConnection_PublishString(impl_->conn, reply.c_str(), "+WPI");
  if (st != NATS_OK) {
    return std::unexpected(Error::make(ErrorCode::unavailable, natsStatus_GetText(st)));
  }
  return {};
}

auto NatsJetStreamClient::term(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply{reply_subject};
  const natsStatus st = natsConnection_PublishString(impl_->conn, reply.c_str(), "+TERM");
  if (st != NATS_OK) {
    return std::unexpected(Error::make(ErrorCode::unavailable, natsStatus_GetText(st)));
  }
  return {};
}

#else

namespace {

enum class NatsFrameKind : std::uint8_t { info, ok, err, ping, pong, msg, hmsg };

struct NatsFrame {
  NatsFrameKind kind{NatsFrameKind::ok};
  std::string subject;
  std::string sid;
  std::string reply;
  std::string text;
  int status_code{0};
  std::vector<std::pair<std::string, std::string>> headers;
  std::string payload;
};

class NatsFrameReader {
 public:
  void append(const char* data, std::size_t len) { buffer_.append(data, len); }

  void reset() { buffer_.clear(); }

  [[nodiscard]] auto next() -> std::optional<Result<NatsFrame>> {
    const auto crlf = buffer_.find("\r\n");
    if (crlf == std::string::npos) {
      return std::nullopt;
    }
    const std::string_view line{buffer_.data(), crlf};
    if (line.starts_with("INFO ")) {
      NatsFrame frame;
      frame.kind = NatsFrameKind::info;
      frame.text = std::string{line.substr(5)};
      buffer_.erase(0, crlf + 2);
      return Result<NatsFrame>{std::move(frame)};
    }
    if (line == "+OK") {
      buffer_.erase(0, crlf + 2);
      NatsFrame frame;
      frame.kind = NatsFrameKind::ok;
      return Result<NatsFrame>{std::move(frame)};
    }
    if (line == "PING") {
      buffer_.erase(0, crlf + 2);
      NatsFrame frame;
      frame.kind = NatsFrameKind::ping;
      return Result<NatsFrame>{std::move(frame)};
    }
    if (line == "PONG") {
      buffer_.erase(0, crlf + 2);
      NatsFrame frame;
      frame.kind = NatsFrameKind::pong;
      return Result<NatsFrame>{std::move(frame)};
    }
    if (line.starts_with("-ERR ")) {
      NatsFrame frame;
      frame.kind = NatsFrameKind::err;
      frame.text = std::string{line.substr(5)};
      buffer_.erase(0, crlf + 2);
      return Result<NatsFrame>{std::move(frame)};
    }
    if (line.starts_with("MSG ") || line.starts_with("HMSG ")) {
      const bool has_headers = line.starts_with("HMSG ");
      std::vector<std::string_view> tokens;
      std::size_t pos = 0;
      while (pos < line.size()) {
        const auto sp = line.find(' ', pos);
        if (sp == std::string_view::npos) {
          tokens.push_back(line.substr(pos));
          break;
        }
        if (sp > pos) {
          tokens.push_back(line.substr(pos, sp - pos));
        }
        pos = sp + 1;
      }
      const std::size_t min_tokens = has_headers ? 5 : 4;
      const std::size_t max_tokens = has_headers ? 6 : 5;
      if (tokens.size() < min_tokens || tokens.size() > max_tokens) {
        buffer_.erase(0, crlf + 2);
        return Result<NatsFrame>{
            std::unexpected(Error::make(ErrorCode::unavailable, "malformed NATS MSG header"))};
      }
      std::size_t hdr_bytes = 0;
      std::size_t total_bytes = 0;
      const bool has_reply = tokens.size() == max_tokens;
      if (has_headers) {
        const auto& htok = tokens[has_reply ? 4 : 3];
        const auto& ttok = tokens[has_reply ? 5 : 4];
        const auto [hp, he] = std::from_chars(htok.data(), htok.data() + htok.size(), hdr_bytes);
        const auto [tp, te] = std::from_chars(ttok.data(), ttok.data() + ttok.size(), total_bytes);
        if (he != std::errc{} || hp != htok.data() + htok.size() || te != std::errc{} ||
            tp != ttok.data() + ttok.size() || hdr_bytes > total_bytes) {
          buffer_.erase(0, crlf + 2);
          return Result<NatsFrame>{
              std::unexpected(Error::make(ErrorCode::unavailable, "invalid HMSG byte counts"))};
        }
      } else {
        const auto& ttok = tokens[has_reply ? 4 : 3];
        const auto [tp, te] = std::from_chars(ttok.data(), ttok.data() + ttok.size(), total_bytes);
        if (te != std::errc{} || tp != ttok.data() + ttok.size()) {
          buffer_.erase(0, crlf + 2);
          return Result<NatsFrame>{
              std::unexpected(Error::make(ErrorCode::unavailable, "invalid MSG byte count"))};
        }
      }
      constexpr std::size_t MAX_FRAME_BYTES = 16U * 1024U * 1024U;
      if (total_bytes > MAX_FRAME_BYTES) {
        buffer_.erase(0, crlf + 2);
        return Result<NatsFrame>{
            std::unexpected(Error::make(ErrorCode::unavailable, "NATS frame exceeds size limit"))};
      }
      const std::size_t needed = crlf + 2 + total_bytes + 2;
      if (buffer_.size() < needed) {
        return std::nullopt;
      }
      NatsFrame frame;
      frame.kind = has_headers ? NatsFrameKind::hmsg : NatsFrameKind::msg;
      frame.subject = std::string{tokens[1]};
      frame.sid = std::string{tokens[2]};
      if (has_reply) {
        frame.reply = std::string{tokens[3]};
      }
      const std::string_view raw_body{buffer_.data() + crlf + 2, total_bytes};
      if (has_headers) {
        const std::string_view hdr_block = raw_body.substr(0, hdr_bytes);
        std::size_t cursor = 0;
        const auto first_end = hdr_block.find("\r\n");
        if (first_end != std::string_view::npos) {
          const auto status_line = hdr_block.substr(0, first_end);
          if (status_line.starts_with("NATS/1.0 ")) {
            const auto code_str = status_line.substr(9, 3);
            int code = 0;
            const auto [cp, ce] =
                std::from_chars(code_str.data(), code_str.data() + code_str.size(), code);
            if (ce == std::errc{} && cp == code_str.data() + code_str.size()) {
              frame.status_code = code;
            }
          }
          cursor = first_end + 2;
        }
        while (cursor < hdr_block.size()) {
          const auto end = hdr_block.find("\r\n", cursor);
          if (end == std::string_view::npos || end == cursor) {
            break;
          }
          const auto hline = hdr_block.substr(cursor, end - cursor);
          const auto colon = hline.find(':');
          if (colon != std::string_view::npos) {
            auto key = hline.substr(0, colon);
            auto val = hline.substr(colon + 1);
            while (!val.empty() && val.front() == ' ') {
              val.remove_prefix(1);
            }
            frame.headers.emplace_back(std::string{key}, std::string{val});
          }
          cursor = end + 2;
        }
        frame.payload = std::string{raw_body.substr(hdr_bytes)};
      } else {
        frame.payload = std::string{raw_body};
      }
      buffer_.erase(0, needed);
      return Result<NatsFrame>{std::move(frame)};
    }
    buffer_.erase(0, crlf + 2);
    return Result<NatsFrame>{
        std::unexpected(Error::make(ErrorCode::unavailable, "unknown NATS protocol line"))};
  }

 private:
  std::string buffer_;
};

auto encode_hpub_cmd(std::string_view subject, std::string_view reply,
                     std::span<const std::pair<std::string, std::string>> headers,
                     std::span<const std::uint8_t> payload) -> Result<std::string> {
  if (subject.empty() || has_crlf_or_nul(subject)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid NATS subject"));
  }
  if (!reply.empty() && has_crlf_or_nul(reply)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid NATS reply subject"));
  }
  std::string hdr_block{"NATS/1.0\r\n"};
  for (const auto& [key, value] : headers) {
    if (key.empty() || has_crlf_or_nul(key) || has_crlf_or_nul(value)) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "invalid NATS header key or value"));
    }
    hdr_block.append(key);
    hdr_block.append(": ");
    hdr_block.append(value);
    hdr_block.append("\r\n");
  }
  hdr_block.append("\r\n");
  const std::size_t total_len = hdr_block.size() + payload.size();
  std::string out;
  out.reserve(64 + subject.size() + reply.size() + total_len);
  out.append("HPUB ");
  out.append(subject);
  if (!reply.empty()) {
    out.push_back(' ');
    out.append(reply);
  }
  out.push_back(' ');
  out.append(std::to_string(hdr_block.size()));
  out.push_back(' ');
  out.append(std::to_string(total_len));
  out.append("\r\n");
  out.append(hdr_block);
  if (!payload.empty()) {
    out.append(reinterpret_cast<const char*>(payload.data()), payload.size());
  }
  out.append("\r\n");
  return out;
}

auto encode_pub_cmd(std::string_view subject, std::string_view reply, std::string_view payload)
    -> std::string {
  std::string out;
  out.reserve(32 + subject.size() + reply.size() + payload.size());
  out.append("PUB ");
  out.append(subject);
  if (!reply.empty()) {
    out.push_back(' ');
    out.append(reply);
  }
  out.push_back(' ');
  out.append(std::to_string(payload.size()));
  out.append("\r\n");
  out.append(payload);
  out.append("\r\n");
  return out;
}

auto is_ip_literal(const std::string& host) -> bool {
  std::array<unsigned char, sizeof(in6_addr)> buf{};
  return inet_pton(AF_INET, host.c_str(), buf.data()) == 1 ||
         inet_pton(AF_INET6, host.c_str(), buf.data()) == 1;
}

auto poll_fd(int fd, short events, int timeout_ms) -> int {
  pollfd pfd{.fd = fd, .events = events, .revents = 0};
  int rc = 0;
  do {
    rc = ::poll(&pfd, 1, timeout_ms);
  } while (rc < 0 && errno == EINTR);
  return rc;
}

class TlsSocket {
 public:
  TlsSocket() = default;
  ~TlsSocket() { close(); }

  TlsSocket(const TlsSocket&) = delete;
  auto operator=(const TlsSocket&) -> TlsSocket& = delete;

  void close() noexcept {
    if (ssl_ != nullptr) {
      SSL_shutdown(ssl_);
      SSL_free(ssl_);
      ssl_ = nullptr;
    }
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  [[nodiscard]] auto is_open() const noexcept -> bool { return fd_ >= 0; }

  [[nodiscard]] auto connect_tcp(const std::string& host, std::uint16_t port, int timeout_ms)
      -> Result<void> {
    close();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    const std::string port_str = std::to_string(port);
    const int gai = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &list);
    if (gai != 0 || list == nullptr) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable,
                      std::string{"NATS DNS resolution failed: "} + gai_strerror(gai)));
    }
    int connected_fd = -1;
    for (addrinfo* cur = list; cur != nullptr; cur = cur->ai_next) {
      const int sock_type = static_cast<int>(
          static_cast<unsigned int>(cur->ai_socktype) |
          static_cast<unsigned int>(SOCK_NONBLOCK) |
          static_cast<unsigned int>(SOCK_CLOEXEC));
      const int sock = ::socket(cur->ai_family, sock_type, cur->ai_protocol);
      if (sock < 0) {
        continue;
      }
      int rc = ::connect(sock, cur->ai_addr, cur->ai_addrlen);
      if (rc == 0) {
        connected_fd = sock;
        break;
      }
      if (errno == EINPROGRESS) {
        const int pr = poll_fd(sock, POLLOUT, timeout_ms);
        if (pr > 0) {
          int so_error = 0;
          socklen_t len = sizeof(so_error);
          if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_error, &len) == 0 && so_error == 0) {
            connected_fd = sock;
            break;
          }
        }
      }
      ::close(sock);
    }
    ::freeaddrinfo(list);
    if (connected_fd < 0) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "NATS TCP connect failed or timed out"));
    }
    fd_ = connected_fd;
    return {};
  }

  [[nodiscard]] auto upgrade_tls(const NatsClientConfig& config) -> Result<void> {
    ctx_ = SSL_CTX_new(TLS_client_method());
    if (ctx_ == nullptr) {
      close();
      return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_CTX_new failed"));
    }
    SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION);
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_load_verify_locations(ctx_, config.tls_ca_file.c_str(), nullptr) != 1) {
      close();
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "failed to load NATS TLS CA bundle"));
    }
    if (!config.tls_cert_file.empty()) {
      if (SSL_CTX_use_certificate_chain_file(ctx_, config.tls_cert_file.c_str()) != 1 ||
          SSL_CTX_use_PrivateKey_file(ctx_, config.tls_key_file.c_str(), SSL_FILETYPE_PEM) != 1 ||
          SSL_CTX_check_private_key(ctx_) != 1) {
        close();
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "failed to load NATS client TLS certificate"));
      }
    }
    ssl_ = SSL_new(ctx_);
    if (ssl_ == nullptr) {
      close();
      return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_new failed"));
    }
    const std::string& server_name =
        config.tls_server_name.empty() ? config.host : config.tls_server_name;
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl_);
    if (is_ip_literal(server_name)) {
      if (X509_VERIFY_PARAM_set1_ip_asc(param, server_name.c_str()) != 1) {
        close();
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "invalid NATS TLS server IP"));
      }
    } else {
      static_cast<void>(SSL_ctrl(ssl_, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                                 const_cast<char*>(server_name.c_str())));
      if (X509_VERIFY_PARAM_set1_host(param, server_name.c_str(), server_name.size()) != 1) {
        close();
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "TLS hostname verify setup failed for NATS"));
      }
    }
    if (SSL_set_fd(ssl_, fd_) != 1) {
      close();
      return std::unexpected(Error::make(ErrorCode::unavailable, "SSL_set_fd failed"));
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(config.connect_timeout_ms);
    while (true) {
      const int rc = SSL_connect(ssl_);
      if (rc == 1) {
        break;
      }
      const int err = SSL_get_error(ssl_, rc);
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        close();
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "NATS TLS handshake timed out"));
      }
      if (err == SSL_ERROR_WANT_READ) {
        static_cast<void>(poll_fd(fd_, POLLIN, static_cast<int>(remaining)));
      } else if (err == SSL_ERROR_WANT_WRITE) {
        static_cast<void>(poll_fd(fd_, POLLOUT, static_cast<int>(remaining)));
      } else {
        close();
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "NATS TLS handshake or verification failed"));
      }
    }
    if (SSL_get_verify_result(ssl_) != X509_V_OK) {
      close();
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "NATS TLS peer certificate verification failed"));
    }
    return {};
  }

  [[nodiscard]] auto write_all(std::string_view data, int timeout_ms) -> Result<void> {
    if (fd_ < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS socket is closed"));
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::size_t offset = 0;
    while (offset < data.size()) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS write timed out"));
      }
      if (ssl_ != nullptr) {
        const int n = SSL_write(ssl_, data.data() + offset,
                                static_cast<int>(data.size() - offset));
        if (n > 0) {
          offset += static_cast<std::size_t>(n);
          continue;
        }
        const int err = SSL_get_error(ssl_, n);
        if (err == SSL_ERROR_WANT_READ) {
          static_cast<void>(poll_fd(fd_, POLLIN, static_cast<int>(remaining)));
          continue;
        }
        if (err == SSL_ERROR_WANT_WRITE) {
          static_cast<void>(poll_fd(fd_, POLLOUT, static_cast<int>(remaining)));
          continue;
        }
        return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS write failed"));
      }
      const ssize_t n = ::send(fd_, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
      if (n > 0) {
        offset += static_cast<std::size_t>(n);
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        static_cast<void>(poll_fd(fd_, POLLOUT, static_cast<int>(remaining)));
        continue;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TCP write failed"));
    }
    return {};
  }

  [[nodiscard]] auto read_into(NatsFrameReader& reader, int timeout_ms) -> Result<bool> {
    if (fd_ < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS socket is closed"));
    }
    std::array<char, 8192> buf{};
    if (ssl_ != nullptr) {
      if (SSL_pending(ssl_) == 0) {
        const int pr = poll_fd(fd_, POLLIN, timeout_ms);
        if (pr == 0) {
          return false;
        }
        if (pr < 0) {
          return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
        }
      }
      const int n = SSL_read(ssl_, buf.data(), static_cast<int>(buf.size()));
      if (n > 0) {
        reader.append(buf.data(), static_cast<std::size_t>(n));
        return true;
      }
      const int err = SSL_get_error(ssl_, n);
      if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        return false;
      }
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TLS connection closed"));
    }
    const int pr = poll_fd(fd_, POLLIN, timeout_ms);
    if (pr == 0) {
      return false;
    }
    if (pr < 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS poll failed"));
    }
    // Socket is SOCK_NONBLOCK and poll()-bounded; MSG_DONTWAIT keeps recv non-blocking under the mutex.
    const ssize_t n = ::recv(fd_, buf.data(), buf.size(), MSG_DONTWAIT);  // NOLINT(clang-analyzer-unix.BlockInCriticalSection)
    if (n > 0) {
      reader.append(buf.data(), static_cast<std::size_t>(n));
      return true;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      return false;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS TCP connection closed"));
  }

 private:
  int fd_{-1};
  SSL_CTX* ctx_{nullptr};
  SSL* ssl_{nullptr};
};

}  // namespace

struct NatsJetStreamClient::Impl {
  explicit Impl(NatsClientConfig cfg) : config(std::move(cfg)) {}

  void close_locked() noexcept {
    socket.close();
    reader.reset();
    ready = false;
    inbox_prefix.clear();
  }

  auto build_connect_locked(const std::optional<std::string>& password,
                            const std::optional<std::string>& token) const -> std::string {
    std::string out{"CONNECT {\"verbose\":false,\"pedantic\":false,\"headers\":true"};
    out.append(",\"lang\":\"cpp\",\"version\":\"1.0\"");
    if (config.tls_enabled) {
      out.append(",\"tls_required\":true");
    }
    if (!config.client_name.empty()) {
      out.append(",\"name\":");
      out.append(json_escape(config.client_name));
    }
    if (password.has_value()) {
      out.append(",\"user\":");
      out.append(json_escape(config.user));
      out.append(",\"pass\":");
      out.append(json_escape(*password));
    }
    if (token.has_value()) {
      out.append(",\"auth_token\":");
      out.append(json_escape(*token));
    }
    out.append("}\r\nPING\r\n");
    return out;
  }

  auto read_frame_locked(int timeout_ms) -> Result<std::optional<NatsFrame>> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
      while (auto parsed = reader.next()) {
        if (!parsed->has_value()) {
          return std::unexpected(parsed->error());
        }
        auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::ping) {
          if (auto pong = socket.write_all("PONG\r\n", config.request_timeout_ms); !pong) {
            return std::unexpected(pong.error());
          }
          continue;
        }
        if (frame.kind == NatsFrameKind::err) {
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
        }
        return std::optional<NatsFrame>{std::move(frame)};
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        return std::optional<NatsFrame>{std::nullopt};
      }
      const int wait_ms = static_cast<int>(remaining < 50 ? remaining : 50);
      auto rec = socket.read_into(reader, wait_ms);
      if (!rec) {
        return std::unexpected(rec.error());
      }
    }
  }

  auto ensure_connected_locked() -> Result<void> {
    if (ready && socket.is_open()) {
      return {};
    }
    close_locked();
    if (auto valid = validate_nats_client_config(config); !valid) {
      return std::unexpected(valid.error());
    }
    auto password = read_secret_env(config.password_env_name);
    if (!password) {
      return std::unexpected(password.error());
    }
    auto token = read_secret_env(config.token_env_name);
    if (!token) {
      return std::unexpected(token.error());
    }
    if (auto tcp = socket.connect_tcp(config.host, config.port, config.connect_timeout_ms); !tcp) {
      return std::unexpected(tcp.error());
    }
    if (config.tls_enabled && config.tls_first) {
      if (auto tls = socket.upgrade_tls(config); !tls) {
        return std::unexpected(tls.error());
      }
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(config.connect_timeout_ms);
    bool saw_info = false;
    bool sent_connect = false;
    bool saw_pong = false;
    while (std::chrono::steady_clock::now() < deadline && !(saw_info && saw_pong)) {
      auto frame = read_frame_locked(200);
      if (!frame) {
        close_locked();
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      if ((*frame)->kind == NatsFrameKind::info && !sent_connect) {
        saw_info = true;
        if (config.tls_enabled && !config.tls_first) {
          if (auto tls = socket.upgrade_tls(config); !tls) {
            close_locked();
            return std::unexpected(tls.error());
          }
        }
        const auto connect_cmd = build_connect_locked(*password, *token);
        if (auto wr = socket.write_all(connect_cmd, config.connect_timeout_ms); !wr) {
          close_locked();
          return std::unexpected(wr.error());
        }
        sent_connect = true;
      } else if ((*frame)->kind == NatsFrameKind::pong) {
        saw_pong = true;
      }
    }
    if (!(saw_info && saw_pong)) {
      close_locked();
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS handshake timed out"));
    }
    auto inbox_hex = make_random_hex(8);
    if (!inbox_hex) {
      close_locked();
      return std::unexpected(inbox_hex.error());
    }
    inbox_prefix = "_INBOX.cms." + *inbox_hex;
    const std::string sub_cmd = "SUB " + inbox_prefix + ".* 1\r\n";
    if (auto sub = socket.write_all(sub_cmd, config.request_timeout_ms); !sub) {
      close_locked();
      return std::unexpected(sub.error());
    }
    ready = true;
    return {};
  }

  auto next_reply_locked() -> std::string {
    reply_seq += 1;
    return inbox_prefix + "." + std::to_string(reply_seq);
  }

  auto wait_reply_locked(std::string_view expected_subject, int timeout_ms)
      -> Result<NatsFrame> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        break;
      }
      auto frame = read_frame_locked(static_cast<int>(remaining < 200 ? remaining : 200));
      if (!frame) {
        close_locked();
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      auto& f = **frame;
      if ((f.kind == NatsFrameKind::msg || f.kind == NatsFrameKind::hmsg) &&
          f.subject == expected_subject) {
        return std::move(f);
      }
    }
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "timed out waiting for JetStream reply"));
  }

  NatsClientConfig config;
  std::mutex mutex;
  TlsSocket socket;
  NatsFrameReader reader;
  std::string inbox_prefix;
  std::uint64_t reply_seq{0};
  bool ready{false};
};

auto NatsJetStreamClient::backend_name() noexcept -> std::string_view {
  return "openssl-jetstream";
}

NatsJetStreamClient::NatsJetStreamClient(NatsClientConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

NatsJetStreamClient::~NatsJetStreamClient() { close(); }

void NatsJetStreamClient::close() noexcept {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  impl_->close_locked();
}

auto NatsJetStreamClient::publish(std::string_view subject,
                                  std::span<const std::pair<std::string, std::string>> headers,
                                  std::span<const std::uint8_t> payload) -> Result<void> {
  auto ack = publish_with_ack(subject, headers, payload);
  if (!ack) {
    return std::unexpected(ack.error());
  }
  return {};
}

auto NatsJetStreamClient::publish_with_ack(
    std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
    std::span<const std::uint8_t> payload) -> Result<PubAck> {
  auto valid_headers = validate_wire_headers(headers);
  if (!valid_headers) {
    return std::unexpected(valid_headers.error());
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (auto ok = impl_->ensure_connected_locked(); !ok) {
      return std::unexpected(ok.error());
    }
    const std::string reply = impl_->next_reply_locked();
    auto cmd = encode_hpub_cmd(subject, reply, headers, payload);
    if (!cmd) {
      return std::unexpected(cmd.error());
    }
    if (auto wr = impl_->socket.write_all(*cmd, impl_->config.request_timeout_ms); !wr) {
      impl_->close_locked();
      if (attempt == 0) {
        continue;
      }
      return std::unexpected(wr.error());
    }
    auto reply_frame = impl_->wait_reply_locked(reply, impl_->config.request_timeout_ms);
    if (!reply_frame) {
      if (attempt == 0 && !impl_->ready) {
        continue;
      }
      return std::unexpected(reply_frame.error());
    }
    if (reply_frame->status_code == 503) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "no JetStream responders for subject"));
    }
    return parse_jetstream_puback(reply_frame->payload);
  }
  return std::unexpected(Error::make(ErrorCode::unavailable, "JetStream publish failed"));
}

auto NatsJetStreamClient::ensure_consumer(const PullConsumerOptions& options) -> Result<void> {
  if (options.stream.empty() || options.durable.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "stream and durable names are required"));
  }
  if (!is_valid_deliver_policy(options.deliver_policy)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid JetStream deliver_policy"));
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply = impl_->next_reply_locked();
  const std::string api_subject =
      "$JS.API.CONSUMER.CREATE." + options.stream + "." + options.durable;
  std::string body = "{\"stream_name\":" + json_escape(options.stream) +
                     ",\"config\":{\"durable_name\":" + json_escape(options.durable) +
                     ",\"ack_policy\":\"explicit\"";
  if (!options.filter_subject.empty()) {
    body.append(",\"filter_subject\":");
    body.append(json_escape(options.filter_subject));
  }
  body.append(",\"deliver_policy\":");
  body.append(json_escape(options.deliver_policy));
  if (options.opt_start_seq > 0) {
    body.append(",\"opt_start_seq\":" + std::to_string(options.opt_start_seq));
  }
  body.append(",\"max_deliver\":" + std::to_string(options.max_deliver) +
              ",\"ack_wait\":" + std::to_string(options.ack_wait_ns) + "}}");
  const auto cmd = encode_pub_cmd(api_subject, reply, body);
  if (auto wr = impl_->socket.write_all(cmd, impl_->config.request_timeout_ms); !wr) {
    impl_->close_locked();
    return std::unexpected(wr.error());
  }
  auto response = impl_->wait_reply_locked(reply, impl_->config.request_timeout_ms);
  if (!response) {
    return std::unexpected(response.error());
  }
  if (response->payload.find("\"error\"") != std::string::npos) {
    const bool exists = response->payload.find("already exists") != std::string::npos ||
                        response->payload.find("10148") != std::string::npos;
    if (!exists) {
      return std::unexpected(Error::make(
          ErrorCode::unavailable, "JetStream consumer create failed: " + response->payload));
    }
  }
  return {};
}

auto NatsJetStreamClient::pull_batch(const PullConsumerOptions& options)
    -> Result<std::vector<NatsMessage>> {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string reply = impl_->next_reply_locked();
  const std::string api_subject =
      "$JS.API.CONSUMER.MSG.NEXT." + options.stream + "." + options.durable;
  const std::int64_t expires_ns = static_cast<std::int64_t>(options.pull_expires_ms) * 1'000'000LL;
  const std::string body = "{\"batch\":" + std::to_string(options.batch_size) +
                           ",\"expires\":" + std::to_string(expires_ns) + ",\"no_wait\":false}";
  if (auto wr = impl_->socket.write_all(encode_pub_cmd(api_subject, reply, body),
                                        impl_->config.request_timeout_ms);
      !wr) {
    impl_->close_locked();
    return std::unexpected(wr.error());
  }
  std::vector<NatsMessage> out;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(options.pull_expires_ms + 300);
  while (static_cast<std::int32_t>(out.size()) < options.batch_size &&
         std::chrono::steady_clock::now() < deadline) {
    auto frame = impl_->read_frame_locked(150);
    if (!frame) {
      impl_->close_locked();
      return std::unexpected(frame.error());
    }
    if (!frame->has_value()) {
      continue;
    }
    auto& f = **frame;
    if ((f.kind != NatsFrameKind::msg && f.kind != NatsFrameKind::hmsg) || f.subject != reply) {
      continue;
    }
    if (f.status_code == 404 || f.status_code == 408) {
      break;
    }
    if (f.status_code >= 300) {
      continue;
    }
    NatsMessage msg;
    msg.subject = f.subject;
    msg.reply_subject = f.reply;
    msg.delivery_count = parse_delivery_count(f.reply);
    msg.headers = std::move(f.headers);
    msg.payload.assign(reinterpret_cast<const std::uint8_t*>(f.payload.data()),
                       reinterpret_cast<const std::uint8_t*>(f.payload.data()) + f.payload.size());
    out.push_back(std::move(msg));
  }
  return out;
}

auto NatsJetStreamClient::ack(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  return impl_->socket.write_all(encode_pub_cmd(reply_subject, "", "+ACK"),
                                 impl_->config.request_timeout_ms);
}

auto NatsJetStreamClient::nak(std::string_view reply_subject, std::chrono::milliseconds delay)
    -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  const std::string body =
      delay.count() > 0
          ? "-NAK {\"delay\":" + std::to_string(delay.count() * 1'000'000LL) + "}"
          : "-NAK";
  return impl_->socket.write_all(encode_pub_cmd(reply_subject, "", body),
                                 impl_->config.request_timeout_ms);
}

auto NatsJetStreamClient::in_progress(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  return impl_->socket.write_all(encode_pub_cmd(reply_subject, "", "+WPI"),
                                 impl_->config.request_timeout_ms);
}

auto NatsJetStreamClient::term(std::string_view reply_subject) -> Result<void> {
  if (reply_subject.empty()) {
    return {};
  }
  std::lock_guard<std::mutex> lock{impl_->mutex};
  if (auto ok = impl_->ensure_connected_locked(); !ok) {
    return std::unexpected(ok.error());
  }
  return impl_->socket.write_all(encode_pub_cmd(reply_subject, "", "+TERM"),
                                 impl_->config.request_timeout_ms);
}

#endif

DomainEventConsumer::DomainEventConsumer(ConsumerTransport& transport, BusPublisher& dlq_publisher,
                                         PullConsumerOptions options, Handler handler)
    : transport_(transport),
      dlq_publisher_(dlq_publisher),
      options_(std::move(options)),
      handler_(std::move(handler)) {}

auto DomainEventConsumer::handle_event(const NatsMessage& message) -> Result<void> {
  if (!handler_) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "DomainEventConsumer has no handler configured"));
  }
  return handler_(message);
}

auto DomainEventConsumer::route_to_dlq(const NatsMessage& message, const Error& /*failure*/)
    -> Result<void> {
  if (options_.dlq_subject.empty()) {
    return {};
  }
  std::string msg_id = find_header_copy(message.headers, HEADER_MSG_ID);
  if (msg_id.empty()) {
    auto generated = make_random_hex(8);
    if (!generated) {
      return std::unexpected(generated.error());
    }
    msg_id = std::move(*generated);
  }
  std::string request_id = find_header_copy(message.headers, HEADER_REQUEST_ID);
  if (request_id.empty()) {
    request_id = "dlq-" + msg_id;
  }
  std::string traceparent = find_header_copy(message.headers, HEADER_TRACEPARENT);
  if (!cms::obs::parse_traceparent(traceparent)) {
    auto generated = cms::obs::generate_trace_context(true);
    if (generated) {
      traceparent = generated->format_traceparent();
    }
  }
  auto headers = build_wire_headers(MessageHeaders{
      .msg_id = "dlq:" + msg_id,
      .traceparent = traceparent,
      .request_id = request_id,
      .proto_type = std::string{DLQ_PROTO_TYPE},
  });
  if (!headers) {
    return std::unexpected(headers.error());
  }
  return dlq_publisher_.publish(options_.dlq_subject, *headers, message.payload);
}

auto DomainEventConsumer::poll_once() -> Result<std::size_t> {
  if (!consumer_ready_) {
    if (auto created = transport_.ensure_consumer(options_); !created) {
      return std::unexpected(created.error());
    }
    consumer_ready_ = true;
  }
  auto batch = transport_.pull_batch(options_);
  if (!batch) {
    return std::unexpected(batch.error());
  }
  for (const auto& msg : *batch) {
    Result<void> outcome;
    try {
      outcome = handle_event(msg);
    } catch (...) {
      outcome = std::unexpected(Error::make(ErrorCode::internal, "domain event handler threw"));
    }
    if (outcome) {
      if (auto acked = transport_.ack(msg.reply_subject); !acked) {
        return std::unexpected(acked.error());
      }
      continue;
    }
    const bool poison = outcome.error().code == ErrorCode::invalid_argument ||
                        outcome.error().code == ErrorCode::not_found ||
                        msg.delivery_count >= options_.max_deliver;
    if (poison) {
      auto dlq = route_to_dlq(msg, outcome.error());
      if (!dlq) {
        static_cast<void>(transport_.nak(msg.reply_subject, std::chrono::milliseconds{500}));
        return std::unexpected(dlq.error());
      }
      if (auto acked = transport_.ack(msg.reply_subject); !acked) {
        return std::unexpected(acked.error());
      }
      continue;
    }
    const auto delay_ms = compute_backoff_ms(msg.delivery_count, RelayPolicy{});
    if (auto nacked = transport_.nak(msg.reply_subject, std::chrono::milliseconds{delay_ms});
        !nacked) {
      return std::unexpected(nacked.error());
    }
  }
  return batch->size();
}

auto DomainEventConsumer::run() -> Result<void> {
  while (!stop_.load(std::memory_order_relaxed)) {
    auto handled = poll_once();
    if (!handled) {
      std::this_thread::sleep_for(std::chrono::milliseconds{100});
    }
  }
  return {};
}

void DomainEventConsumer::stop() noexcept { stop_.store(true, std::memory_order_relaxed); }

}  // namespace cms::bus
