#include <cms/classroom/event_mesh.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/classroom/gradebook_timer.hpp>
#include <cms/classroom/lms_store.hpp>
#include <cms/db/outbox_store.hpp>
#include <cms/obs/observability.hpp>

namespace cms::classroom {
namespace {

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

  [[nodiscard]] auto read_fixed64() -> Result<double> {
    if (data_.size() - pos_ < 8U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated protobuf double"));
    }
    std::uint64_t bits = 0;
    for (unsigned i = 0; i < 8U; ++i) {
      bits |= static_cast<std::uint64_t>(data_[pos_ + i]) << (i * 8U);
    }
    pos_ += 8U;
    return std::bit_cast<double>(bits);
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
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated protobuf field"));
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
          return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated protobuf field"));
        }
        pos_ += 4U;
        return {};
      default:
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "unsupported protobuf wire type"));
    }
  }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t pos_{0};
};

auto read_string_field(WireReader& reader) -> Result<std::string> {
  auto bytes = reader.read_bytes();
  if (!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}


constexpr std::int64_t DOMAIN_ACK_WAIT_NS = 30'000'000'000LL;
constexpr std::int64_t CONTROL_ACK_WAIT_NS = 10'000'000'000LL;
constexpr std::int32_t DOMAIN_MAX_DELIVER = 10;
constexpr std::int32_t CONTROL_MAX_DELIVER = 10;
constexpr std::int32_t DEFAULT_BATCH_SIZE = 16;
constexpr std::int64_t MAX_BACKOFF_SECONDS = 3600;
constexpr std::int64_t IDEMPOTENCY_TTL_HOURS = 168;
constexpr cms::bus::RelayPolicy RELAY_POLICY{};

auto from_environment(std::string_view name) -> std::string {
  const auto* value = std::getenv(std::string{name}.c_str());
  return value == nullptr ? std::string{} : std::string{value};
}

auto first_non_empty(std::initializer_list<std::string_view> names) -> std::string {
  for (const auto name : names) {
    if (auto value = from_environment(name); !value.empty()) {
      return value;
    }
  }
  return {};
}

auto parse_nats_url(std::string_view url) -> Result<cms::bus::NatsClientConfig> {
  auto config = cms::bus::NatsClientConfig{};
  auto rest = std::string_view{};
  if (url.starts_with("tls://")) {
    config.tls_enabled = true;
    config.require_tls = true;
    rest = url.substr(6);
  } else if (url.starts_with("nats://")) {
    config.tls_enabled = false;
    config.require_tls = false;
    rest = url.substr(7);
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL must start with nats:// or tls://"));
  }
  if (rest.empty() || rest.find_first_of("?#/ \t\r\n") != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL is malformed"));
  }
  const auto at = rest.find('@');
  auto password_from_url = std::string{};
  if (at != std::string_view::npos) {
    const auto credentials = rest.substr(0, at);
    const auto colon = credentials.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == credentials.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL credentials are malformed"));
    }
    config.user = std::string{credentials.substr(0, colon)};
    password_from_url = std::string{credentials.substr(colon + 1)};
    rest = rest.substr(at + 1);
  }
  auto port = std::string{"4222"};
  if (rest.starts_with('[')) {
    const auto close = rest.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL IPv6 host is malformed"));
    }
    config.host = std::string{rest.substr(1, close - 1)};
    if (close + 1 < rest.size()) {
      if (rest[close + 1] != ':') {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL port is malformed"));
      }
      port = std::string{rest.substr(close + 2)};
    }
  } else {
    const auto colon = rest.rfind(':');
    if (colon != std::string_view::npos) {
      config.host = std::string{rest.substr(0, colon)};
      port = std::string{rest.substr(colon + 1)};
    } else {
      config.host = std::string{rest};
    }
  }
  auto parsed_port = 0U;
  const auto [ptr, ec] = std::from_chars(port.data(), port.data() + port.size(), parsed_port);
  if (ec != std::errc{} || ptr != port.data() + port.size() || parsed_port == 0 ||
      parsed_port > 65535) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL port is out of range"));
  }
  config.port = static_cast<std::uint16_t>(parsed_port);
  config.client_name = "cms-classroom";
  if (config.tls_enabled) {
    config.tls_ca_file =
        first_non_empty({"CMS_NATS_CA_FILE", "CMS_MTLS_CA_FILE", "CMS_S3_CA_FILE"});
    config.tls_cert_file = first_non_empty({"CMS_NATS_CERT_FILE", "CMS_MTLS_CERT_FILE"});
    config.tls_key_file = first_non_empty({"CMS_NATS_KEY_FILE", "CMS_MTLS_KEY_FILE"});
    config.tls_server_name = from_environment("CMS_NATS_SERVER_NAME");
  }
  if (!config.user.empty()) {
    if (!password_from_url.empty()) {
      ::setenv("CMS_NATS_PASSWORD", password_from_url.c_str(), 1);
      config.password_env_name = "CMS_NATS_PASSWORD";
    } else if (auto password = from_environment("CMS_NATS_PASSWORD"); !password.empty()) {
      config.password_env_name = "CMS_NATS_PASSWORD";
    }
  }
  return config;
}

auto with_traceparent(std::string_view raw) -> std::string {
  if (cms::obs::parse_traceparent(raw).has_value()) {
    return std::string{raw};
  }
  auto generated = cms::obs::generate_trace_context(true);
  return generated.has_value() ? generated->format_traceparent() : std::string{raw};
}

auto stream_for_subject(std::string_view subject) -> std::string {
  if (subject.starts_with("cms.judge.jobs.")) {
    return "CMS_JUDGE_JOBS";
  }
  if (subject.starts_with("cms.judge.events.")) {
    return "CMS_JUDGE_EVENTS";
  }
  if (subject.starts_with("cms.control.")) {
    return "CMS_CONTROL_EVENTS";
  }
  return "CMS_DOMAIN_EVENTS";
}

auto claim_due(cms::db::PgPool& pool, std::int32_t batch_size, std::int64_t lease_seconds)
    -> Result<std::vector<cms::bus::OutboxEntry>> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = cms::db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto claimed = cms::db::OutboxStore::claim_due_leased(*tx, batch_size, lease_seconds);
  if (!claimed.has_value()) {
    return std::unexpected(claimed.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  auto entries = std::vector<cms::bus::OutboxEntry>{};
  entries.reserve(claimed->size());
  for (const auto& record : *claimed) {
    entries.push_back(cms::bus::OutboxEntry{
        .id = record.id,
        .stream_name = stream_for_subject(record.subject),
        .subject = record.subject,
        .proto_type = record.payload_proto_type,
        .payload = std::vector<std::uint8_t>{
            reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()),
            reinterpret_cast<const std::uint8_t*>(record.payload_bytes.data()) +
                record.payload_bytes.size()},
        .request_id = record.request_id.empty() ? std::string{"cms-classroom-relay"}
                                                : record.request_id,
        .traceparent = with_traceparent(record.traceparent),
        .attempts = record.attempts,
        .next_attempt_epoch_ms = 0,
        .last_error = record.last_error.value_or(std::string{}),
        .published = record.published_at.has_value(),
        .dead_lettered = false,
    });
  }
  return entries;
}

auto mark_published(cms::db::PgPool& pool, std::string_view id) -> Result<void> {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = cms::db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto marked = cms::db::OutboxStore::mark_published(*tx, id);
  if (!marked.has_value()) {
    return std::unexpected(marked.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

auto record_failure(cms::db::PgPool& pool, std::string_view id, std::int64_t backoff_ms,
                    std::string_view reason) -> Result<void> {
  const auto seconds =
      std::clamp<std::int64_t>((backoff_ms + 999) / 1000, 1, MAX_BACKOFF_SECONDS);
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = cms::db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto recorded = cms::db::OutboxStore::record_failure(*tx, id, seconds, reason);
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

auto header_value(const cms::bus::NatsMessage& message, std::string_view name) -> std::string {
  for (const auto& [key, value] : message.headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

[[nodiscard]] auto payload_span(const cms::bus::NatsMessage& message)
    -> std::span<const std::uint8_t> {
  return message.payload;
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
  if (principal_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "account_closed principal_id is missing"));
  }
  return principal_id;
}

struct GradedEvent {
  std::string submission_id;
  std::string run_id;
  std::string principal_id;
  std::string assignment_id;
  double total_score{0.0};
  double max_score{0.0};
  std::optional<std::int64_t> finished_at_us;
};

auto timestamp_micros(std::span<const std::uint8_t> payload)
    -> Result<std::optional<std::int64_t>> {
  auto reader = WireReader{payload};
  std::int64_t seconds = 0;
  std::int64_t nanos = 0;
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
      seconds = static_cast<std::int64_t>(*value);
    } else if (tag->first == 2U && tag->second == 0U) {
      auto value = reader.read_varint();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      nanos = static_cast<std::int64_t>(*value);
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  if (seconds < 0 || nanos < 0 || nanos >= 1'000'000'000LL) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "event timestamp is invalid"));
  }
  return std::optional<std::int64_t>{seconds * 1'000'000LL + nanos / 1000LL};
}

auto decode_graded(std::span<const std::uint8_t> payload) -> Result<GradedEvent> {
  auto reader = WireReader{payload};
  auto event = GradedEvent{};
  while (!reader.done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->second == 2U &&
        (tag->first == 1U || tag->first == 2U || tag->first == 3U || tag->first == 5U ||
         tag->first == 6U)) {
      auto text = read_string_field(reader);
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      if (tag->first == 1U) {
        event.submission_id = std::move(*text);
      } else if (tag->first == 2U) {
        event.run_id = std::move(*text);
      } else if (tag->first == 3U) {
        event.principal_id = std::move(*text);
      } else if (tag->first == 6U) {
        event.assignment_id = std::move(*text);
      }
    } else if ((tag->first == 9U || tag->first == 10U) && tag->second == 1U) {
      auto value = reader.read_fixed64();
      if (!value.has_value()) {
        return std::unexpected(value.error());
      }
      if (tag->first == 9U) {
        event.total_score = *value;
      } else {
        event.max_score = *value;
      }
    } else if (tag->first == 11U && tag->second == 2U) {
      auto bytes = reader.read_bytes();
      if (!bytes.has_value()) {
        return std::unexpected(bytes.error());
      }
      auto micros = timestamp_micros(*bytes);
      if (!micros.has_value()) {
        return std::unexpected(micros.error());
      }
      event.finished_at_us = *micros;
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  return event;
}

struct ControlSnapshot {
  std::int64_t active_version{0};
  std::string digest;
  std::vector<std::string> changed_keys;
};

auto decode_control_snapshot(std::span<const std::uint8_t> payload) -> Result<ControlSnapshot> {
  auto reader = WireReader{payload};
  auto out = ControlSnapshot{};
  while (!reader.done()) {
    auto tag = reader.read_tag();
    if (!tag.has_value()) {
      return std::unexpected(tag.error());
    }
    if (tag->first == 1U && tag->second == 0U) {
      auto version = reader.read_varint();
      if (!version.has_value()) {
        return std::unexpected(version.error());
      }
      out.active_version = static_cast<std::int64_t>(*version);
    } else if ((tag->first == 2U || tag->first == 3U) && tag->second == 2U) {
      auto text = read_string_field(reader);
      if (!text.has_value()) {
        return std::unexpected(text.error());
      }
      if (tag->first == 2U) {
        out.digest = std::move(*text);
      } else {
        out.changed_keys.push_back(std::move(*text));
      }
    } else if (auto skipped = reader.skip(tag->second); !skipped.has_value()) {
      return std::unexpected(skipped.error());
    }
  }
  return out;
}

auto erasure_actor() -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = "cms-auth";
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = "auth";
  actor.effective_caps.grant(cms::authz::Capability::user_write);
  return actor;
}

auto grade_actor() -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = "cms-submission";
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = "submission";
  actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  return actor;
}

auto claim_event_idempotency(db::PgTransaction& tx, std::string_view event_key,
                             std::string_view response_ref) -> Result<bool> {
  const std::array<db::PgParam, 4> params{
      db::PgParam::text("submission"),
      db::PgParam::text("ClassroomSubmissionGraded"),
      db::PgParam::text(event_key),
      db::PgParam::text(response_ref),
  };
  auto inserted = tx.exec_params(
      "INSERT INTO idempotency_keys"
      "  (caller_service, rpc_name, idempotency_key, response_ref, expires_at)"
      " VALUES ($1, $2, $3, $4, now() + make_interval(hours => $5::int))"
      " ON CONFLICT (caller_service, rpc_name, idempotency_key) DO NOTHING",
      std::array<db::PgParam, 5>{params[0], params[1], params[2], params[3],
                                 db::PgParam::int32(static_cast<std::int32_t>(
                                     IDEMPOTENCY_TTL_HOURS))});
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  return inserted->affected_rows() > 0;
}

auto on_account_closed(cms::db::PgPool& pool, const cms::bus::NatsMessage& message)
    -> Result<void> {
  auto principal_id = decode_account_closed(payload_span(message));
  if (!principal_id.has_value()) {
    return std::unexpected(principal_id.error());
  }
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto erased = cms::classroom::handle_account_closed(*tx, erasure_actor(), *principal_id);
  if (!erased.has_value()) {
    return std::unexpected(erased.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

auto on_submission_graded(cms::db::PgPool& pool, const cms::bus::NatsMessage& message)
    -> Result<void> {
  auto event = decode_graded(payload_span(message));
  if (!event.has_value()) {
    return std::unexpected(event.error());
  }
  if (event->assignment_id.empty()) {
    return {};
  }
  if (!(event->max_score > 0.0) || !std::isfinite(event->max_score) ||
      !std::isfinite(event->total_score) || event->total_score < 0.0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "graded event scores are invalid"));
  }
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return std::unexpected(connection.error());
  }
  auto tx = db::PgTransaction::begin(*connection);
  if (!tx.has_value()) {
    return std::unexpected(tx.error());
  }
  auto event_key = header_value(message, "Nats-Msg-Id");
  if (event_key.empty()) {
    event_key = "graded:" + event->submission_id + ":" + event->run_id;
  }
  auto fresh = claim_event_idempotency(
      *tx, event_key, event->assignment_id + ":" + event->principal_id);
  if (!fresh.has_value()) {
    return std::unexpected(fresh.error());
  }
  if (!*fresh) {
    if (auto committed = tx->commit(); !committed.has_value()) {
      return std::unexpected(committed.error());
    }
    return {};
  }
  auto assignment = load_assignment(*tx, event->assignment_id);
  if (!assignment.has_value()) {
    return std::unexpected(assignment.error());
  }
  const double normalized = std::clamp(event->total_score / event->max_score, 0.0, 1.0);
  auto recorded = record_graded_submission(
      *tx, grade_actor(),
      GradedSubmission{
          .assignment_id = event->assignment_id,
          .principal_id = event->principal_id,
          .raw_score = normalized * assignment->max_score,
          .submitted_at_us = event->finished_at_us,
      });
  if (!recorded.has_value()) {
    return std::unexpected(recorded.error());
  }
  if (auto committed = tx->commit(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return {};
}

}  // namespace

auto load_classroom_nats_config_from_env() -> Result<cms::bus::NatsClientConfig> {
  const auto url = from_environment("CMS_NATS_URL");
  if (url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL is not set"));
  }
  auto config = parse_nats_url(url);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  if (auto valid = cms::bus::validate_nats_client_config(*config); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return config;
}

auto classroom_instance_name() -> std::string {
  const auto instance = from_environment("CMS_INSTANCE_ID");
  return instance.empty() ? std::string{"default"} : instance;
}

auto classroom_domain_consumer_options() -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_DOMAIN_EVENTS",
      .durable = std::string{CLASSROOM_DOMAIN_DURABLE},
      .filter_subject = "cms.domain.>",
      .dlq_subject = std::string{CLASSROOM_DOMAIN_DLQ_SUBJECT},
      .max_deliver = DOMAIN_MAX_DELIVER,
      .ack_wait_ns = DOMAIN_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = 1000,
  };
}

auto classroom_control_consumer_options(std::string_view instance)
    -> cms::bus::PullConsumerOptions {
  return cms::bus::PullConsumerOptions{
      .stream = "CMS_CONTROL_EVENTS",
      .durable = std::string{CLASSROOM_CONFIG_WATCHER_PREFIX} + std::string{instance},
      .filter_subject = "cms.control.>",
      .dlq_subject = std::string{CLASSROOM_CONTROL_DLQ_SUBJECT},
      .max_deliver = CONTROL_MAX_DELIVER,
      .ack_wait_ns = CONTROL_ACK_WAIT_NS,
      .batch_size = DEFAULT_BATCH_SIZE,
      .pull_expires_ms = 1000,
  };
}

auto classroom_relay_outbox_once(cms::db::PgPool& pool, cms::bus::BusPublisher& publisher,
                                 std::int32_t batch_size) -> Result<cms::bus::OutboxBatchReport> {
  if (batch_size <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "outbox relay batch_size must be >= 1"));
  }
  auto relay = cms::bus::OutboxRelay{publisher, RELAY_POLICY};
  const auto adapter = cms::bus::OutboxStoreAdapter{
      .claim_due = [&pool](std::int32_t batch) { return claim_due(pool, batch, 60); },
      .mark_published = [&pool](std::string_view id) { return mark_published(pool, id); },
      .record_failure = [&pool](std::string_view id, std::int64_t backoff_ms,
                                std::string_view reason) {
        return record_failure(pool, id, backoff_ms, reason);
      },
  };
  return relay.relay_batch(adapter, batch_size);
}

auto ClassroomLiveConfig::version() const -> std::int64_t {
  const auto lock = std::lock_guard{mutex};
  return active_version;
}

auto handle_classroom_domain_event(cms::db::PgPool& pool, const cms::bus::NatsMessage& message)
    -> Result<void> {
  if (message.subject == "cms.domain.auth.account_closed") {
    return on_account_closed(pool, message);
  }
  if (message.subject == "cms.domain.submission.graded") {
    return on_submission_graded(pool, message);
  }
  return {};
}

auto handle_classroom_control_event(ClassroomLiveConfig& live,
                                    const cms::bus::NatsMessage& message) -> Result<void> {
  if (message.subject == "cms.control.snapshot.updated") {
    auto event = decode_control_snapshot(payload_span(message));
    if (!event.has_value()) {
      return std::unexpected(event.error());
    }
    if (event->active_version <= 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "control snapshot version must be positive"));
    }
    {
      const auto lock = std::lock_guard{live.mutex};
      if (event->active_version > live.active_version) {
        live.active_version = event->active_version;
        live.snapshot_digest = event->digest;
        live.changed_keys = event->changed_keys;
      }
    }
    return {};
  }
  if (message.subject == "cms.control.cache.invalidate") {
    auto event = WireReader{payload_span(message)};
    (void)event;
    return {};
  }
  return {};
}

}  // namespace cms::classroom
