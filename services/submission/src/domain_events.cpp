#include <cms/submission/domain_events.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::submission {
namespace {

constexpr std::int64_t JUDGE_ACK_WAIT_NS = 15'000'000'000LL;
constexpr std::int64_t DOMAIN_ACK_WAIT_NS = 30'000'000'000LL;
constexpr std::int64_t CONTROL_ACK_WAIT_NS = 10'000'000'000LL;
constexpr std::int32_t JUDGE_MAX_DELIVER = 8;
constexpr std::int32_t DOMAIN_MAX_DELIVER = 10;
constexpr std::int32_t CONTROL_MAX_DELIVER = 10;
constexpr std::int32_t DEFAULT_BATCH_SIZE = 8;

class WireReader {
 public:
  explicit WireReader(std::span<const std::uint8_t> data) : data_(data) {}

  [[nodiscard]] auto done() const noexcept -> bool { return pos_ >= data_.size(); }

  [[nodiscard]] auto read_tag() -> Result<std::pair<std::uint32_t, unsigned>> {
    auto tag = read_varint();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    return std::pair<std::uint32_t, unsigned>{static_cast<std::uint32_t>(*tag >> 3U),
                                              static_cast<unsigned>(*tag & 0x07U)};
  }

  [[nodiscard]] auto read_varint() -> Result<std::uint64_t> {
    std::uint64_t value = 0;
    unsigned shift = 0;
    while (pos_ < data_.size() && shift <= 63U) {
      const auto byte = data_[pos_++];
      value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
      if ((byte & 0x80U) == 0U) {
        return value;
      }
      shift += 7U;
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "malformed protobuf varint"));
  }

  [[nodiscard]] auto read_bytes() -> Result<std::span<const std::uint8_t>> {
    auto length = read_varint();
    if (!length.has_value()) {
      return std::unexpected(length.error());
    }
    if (*length > data_.size() - pos_) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated protobuf field"));
    }
    auto slice = data_.subspan(pos_, static_cast<std::size_t>(*length));
    pos_ += static_cast<std::size_t>(*length);
    return slice;
  }

  [[nodiscard]] auto skip(unsigned wire_type) -> Result<void> {
    switch (wire_type) {
      case 0U:
        if (auto value = read_varint(); !value.has_value()) {
          return std::unexpected(value.error());
        }
        return {};
      case 1U:
        if (data_.size() - pos_ < 8U) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "truncated protobuf field"));
        }
        pos_ += 8U;
        return {};
      case 2U: {
        auto bytes = read_bytes();
        if (!bytes.has_value()) {
          return std::unexpected(bytes.error());
        }
        return {};
      }
      case 5U:
        if (data_.size() - pos_ < 4U) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "truncated protobuf field"));
        }
        pos_ += 4U;
        return {};
      default:
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unsupported protobuf wire type"));
    }
  }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t pos_{0};
};

void append_varint(std::vector<std::byte>& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::byte>((value & 0x7FU) | 0x80U));
    value >>= 7U;
  }
  out.push_back(static_cast<std::byte>(value));
}

void append_string_field(std::vector<std::byte>& out, std::uint32_t field, std::string_view value) {
  if (value.empty()) {
    return;
  }
  append_varint(out, (static_cast<std::uint64_t>(field) << 3U) | 2U);
  append_varint(out, value.size());
  for (const char ch : value) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
}

void append_message_field(std::vector<std::byte>& out, std::uint32_t field,
                          std::span<const std::byte> payload) {
  append_varint(out, (static_cast<std::uint64_t>(field) << 3U) | 2U);
  append_varint(out, payload.size());
  out.insert(out.end(), payload.begin(), payload.end());
}

void append_uint_field(std::vector<std::byte>& out, std::uint32_t field, std::uint64_t value) {
  if (value == 0) {
    return;
  }
  append_varint(out, static_cast<std::uint64_t>(field) << 3U);
  append_varint(out, value);
}

auto read_string_field(WireReader& reader) -> Result<std::string> {
  auto bytes = reader.read_bytes();
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

[[nodiscard]] auto payload_span(const cms::bus::NatsMessage& message)
    -> std::span<const std::uint8_t> {
  return message.payload;
}

auto header_value(const cms::bus::NatsMessage& message, std::string_view name) -> std::string {
  for (const auto& [key, value] : message.headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

auto is_uuid_like(std::string_view text) -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (text[i] != '-') {
        return false;
      }
      continue;
    }
    const char ch = text[i];
    const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                     (ch >= 'A' && ch <= 'F');
    if (!hex) {
      return false;
    }
  }
  return true;
}

auto decode_account_closed(std::span<const std::uint8_t> payload) -> Result<std::string> {
  auto reader = WireReader{payload};
  auto principal_id = std::string{};
  while (!reader.done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->first == 1U && tag->second == 2U) {
      auto text = read_string_field(reader);
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      principal_id = std::move(*text);
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  if (!is_uuid_like(principal_id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "account_closed principal_id is not a UUID"));
  }
  return principal_id;
}

auto decode_source_delete(std::span<const std::uint8_t> payload) -> Result<std::string> {
  auto reader = WireReader{payload};
  auto bucket = std::string{};
  auto key = std::string{};
  while (!reader.done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->first == 3U && tag->second == 2U) {
      auto bytes = reader.read_bytes();
      if (!bytes.has_value()) {
        return std::unexpected(bytes.error());
      }
      auto object_reader = WireReader{*bytes};
      while (!object_reader.done()) {
        auto inner = object_reader.read_tag();
        if (!inner.has_value()) {
          return std::unexpected(inner.error());
        }
        if ((inner->first == 1U || inner->first == 2U) && inner->second == 2U) {
          auto text = read_string_field(object_reader);
          if (!text.has_value()) {
            return std::unexpected(text.error());
          }
          if (inner->first == 1U) {
            bucket = std::move(*text);
          } else {
            key = std::move(*text);
          }
        } else if (auto skipped = object_reader.skip(inner->second); !skipped.has_value()) {
          return std::unexpected(skipped.error());
        }
      }
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  if (bucket.empty() || key.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "source_delete object ref is missing"));
  }
  return bucket + "\n" + key;
}

auto decode_control_snapshot(std::span<const std::uint8_t> payload)
    -> Result<std::pair<std::int64_t, std::pair<std::string, std::vector<std::string>>>> {
  auto reader = WireReader{payload};
  auto version = std::int64_t{0};
  auto digest = std::string{};
  auto changed = std::vector<std::string>{};
  while (!reader.done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->first == 1U && tag->second == 0U) {
      auto value = reader.read_varint();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      version = static_cast<std::int64_t>(*value);
    } else if ((tag->first == 2U || tag->first == 3U) && tag->second == 2U) {
      auto text = read_string_field(reader);
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      if (tag->first == 2U) {
        digest = std::move(*text);
      } else {
        changed.push_back(std::move(*text));
      }
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  return std::pair<std::int64_t, std::pair<std::string, std::vector<std::string>>>{
      version, std::pair<std::string, std::vector<std::string>>{std::move(digest),
                                                                std::move(changed)}};
}

auto handle_account_closed(SubmissionStore& store, const cms::authz::ActorContext& actor,
                           const cms::bus::NatsMessage& message) -> Result<void> {
  auto principal_id = decode_account_closed(payload_span(message));
  if (!principal_id.has_value()) {
    return std::unexpected(principal_id.error());
  }
  const auto request_id = header_value(message, "x-request-id");
  const auto traceparent = header_value(message, "traceparent");
  auto erased = store.erase_principal(actor, *principal_id, request_id, traceparent);
  if (!erased.has_value()) {
    return std::unexpected(erased.error());
  }
  return {};
}

auto handle_source_delete(S3SourceObjectStore& source_store, const cms::bus::NatsMessage& message)
    -> Result<void> {
  auto location = decode_source_delete(payload_span(message));
  if (!location.has_value()) {
    return std::unexpected(location.error());
  }
  const auto separator = location->find('\n');
  const auto bucket = std::string_view{*location}.substr(0, separator);
  const auto key = std::string_view{*location}.substr(separator + 1);
  return source_store.delete_object(bucket, key);
}

}  // namespace

auto encode_submission_source_delete_event(std::string_view submission_id,
                                           std::string_view principal_id,
                                           const cms::judge::wire::ObjectRef& ref,
                                           std::string_view request_id)
    -> Result<std::vector<std::byte>> {
  if (submission_id.empty() || principal_id.empty() || ref.bucket.empty() || ref.key.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "source_delete event fields are incomplete"));
  }
  auto object_ref = std::vector<std::byte>{};
  append_string_field(object_ref, 1, ref.bucket);
  append_string_field(object_ref, 2, ref.key);
  append_string_field(object_ref, 3, ref.sha256_hex);
  if (ref.size_bytes > 0) {
    append_uint_field(object_ref, 4, static_cast<std::uint64_t>(ref.size_bytes));
  }
  auto out = std::vector<std::byte>{};
  append_string_field(out, 1, submission_id);
  append_string_field(out, 2, principal_id);
  append_message_field(out, 3, object_ref);
  append_string_field(out, 5, request_id);
  return out;
}

auto submission_event_actor() -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = "cms-submission";
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = "submission";
  actor.effective_caps.grant(cms::authz::Capability::submission_read);
  actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  actor.effective_caps.grant(cms::authz::Capability::user_write);
  return actor;
}

auto submission_domain_consumer_options() -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_DOMAIN_EVENTS",
      .durable = std::string{SUBMISSION_DOMAIN_DURABLE},
      .filter_subject = "cms.domain.>",
      .dlq_subject = std::string{DOMAIN_EVENTS_DLQ_SUBJECT},
      .max_deliver = DOMAIN_MAX_DELIVER,
      .ack_wait_ns = DOMAIN_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = 1000,
  };
}

auto submission_judge_event_consumer_options() -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_JUDGE_EVENTS",
      .durable = std::string{JUDGE_EVENTS_DURABLE},
      .filter_subject = "cms.judge.events.submission.>",
      .dlq_subject = std::string{JUDGE_EVENTS_DLQ_SUBJECT},
      .max_deliver = JUDGE_MAX_DELIVER,
      .ack_wait_ns = JUDGE_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = 1000,
  };
}

auto submission_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_CONTROL_EVENTS",
      .durable = std::string{SUBMISSION_CONFIG_WATCHER_PREFIX} + std::string{instance},
      .filter_subject = "cms.control.>",
      .dlq_subject = std::string{CONTROL_EVENTS_DLQ_SUBJECT},
      .max_deliver = CONTROL_MAX_DELIVER,
      .ack_wait_ns = CONTROL_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = 1000,
  };
}

auto handle_submission_domain_event(SubmissionStore& store, S3SourceObjectStore& source_store,
                                    const cms::authz::ActorContext& actor,
                                    const cms::bus::NatsMessage& message) -> Result<void> {
  if (message.subject == "cms.domain.auth.account_closed") {
    return handle_account_closed(store, actor, message);
  }
  if (message.subject == "cms.domain.submission.source_delete") {
    return handle_source_delete(source_store, message);
  }
  return {};
}

auto SubmissionLiveConfig::version() const -> std::int64_t {
  const auto lock = std::lock_guard{mutex};
  return active_version;
}

auto handle_submission_control_event(SubmissionLiveConfig& config,
                                     const cms::bus::NatsMessage& message) -> Result<void> {
  if (message.subject == "cms.control.snapshot.updated") {
    auto decoded = decode_control_snapshot(payload_span(message));
    if (!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    if (decoded->first <= 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "control snapshot version must be positive"));
    }
    {
      const auto lock = std::lock_guard{config.mutex};
      if (decoded->first > config.active_version) {
        config.active_version = decoded->first;
        config.snapshot_digest = decoded->second.first;
        config.changed_keys = decoded->second.second;
      }
    }
    return {};
  }
  if (message.subject == "cms.control.cache.invalidate") {
    auto reader = WireReader{payload_span(message)};
    while (!reader.done()) {
      auto tag = reader.read_tag();
      if (!tag.has_value()) {
        return std::unexpected(tag.error());
      }
      if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
        return std::unexpected(skipped.error());
      }
    }
    return {};
  }
  return {};
}

}  // namespace cms::submission
