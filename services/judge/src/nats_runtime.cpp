#include <cms/judge/nats_runtime.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/judge/wire_protocol.hpp>

#include "nats_protocol.hpp"

namespace cms::judge::runtime {
namespace {

constexpr int REQUEST_TIMEOUT_MS = 5000;
constexpr int PULL_GRACE_MS = 500;
constexpr std::string_view INBOX_SID = "1";
constexpr std::string_view STREAM_SEQUENCE_PREFIX = "$JS.ACK.";

auto delivery_count_from_reply(std::string_view reply) noexcept -> std::int32_t {
  if (!reply.starts_with(STREAM_SEQUENCE_PREFIX)) {
    return 1;
  }
  auto rest = reply.substr(STREAM_SEQUENCE_PREFIX.size());
  for (int token_index = 0;; ++token_index) {
    const auto dot = rest.find('.');
    const auto token = dot == std::string_view::npos ? rest : rest.substr(0, dot);
    if (token_index == 2) {
      auto delivered = 0;
      const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), delivered);
      return ec == std::errc{} && ptr == token.data() + token.size() && delivered > 0 ? delivered
                                                                                       : 1;
    }
    if (dot == std::string_view::npos) {
      return 1;
    }
    rest = rest.substr(dot + 1);
  }
}

auto payload_text(const std::vector<std::byte>& payload) -> std::string_view {
  return {reinterpret_cast<const char*>(payload.data()), payload.size()};
}

auto bytes_to_payload(std::string_view text) -> std::vector<std::byte> {
  auto payload = std::vector<std::byte>(text.size());
  if (!text.empty()) {
    std::memcpy(payload.data(), text.data(), text.size());
  }
  return payload;
}

void append_json_string(std::string& out, std::string_view text) {
  out.push_back('"');
  for (const char ch : text) {
    if (ch == '"' || ch == '\\') {
      out.push_back('\\');
    }
    out.push_back(ch);
  }
  out.push_back('"');
}

auto validate_consumer_options(const JudgeJobConsumerOptions& options) -> Result<void> {
  if (options.stream.empty() || options.durable.empty() || options.filter_subject.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge consumer stream, durable and filter are required"));
  }
  if (options.ack_wait_ms < 1) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge consumer ack wait must be >= 1 ms"));
  }
  if (options.max_deliver < 1 || options.max_ack_pending < 1 || options.pull_expires_ms < 1) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "judge consumer max_deliver, max_ack_pending and pull expires must be >= 1"));
  }
  return {};
}

auto validate_job_headers(const std::vector<std::pair<std::string, std::string>>& headers)
    -> Result<void> {
  auto wire_headers = cms::bus::validate_wire_headers(headers);
  if (!wire_headers.has_value()) {
    return std::unexpected(wire_headers.error());
  }
  if (wire_headers->proto_type != wire::JUDGE_JOB_PROTO_TYPE) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge job x-cms-proto-type is not cms.v1.JudgeJob"));
  }
  return {};
}

auto read_message_frame(detail::NatsConnection& connection, detail::NatsFrameReader& reader,
                        int timeout_ms) -> Result<std::optional<detail::NatsFrame>> {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    while (auto parsed = reader.next()) {
      if (!parsed->has_value()) {
        return std::unexpected(parsed->error());
      }
      const auto& frame = **parsed;
      if (frame.kind == detail::NatsFrameKind::ping) {
        if (auto ponged = connection.write_all("PONG\r\n"); !ponged.has_value()) {
          return std::unexpected(ponged.error());
        }
        continue;
      }
      if (frame.kind == detail::NatsFrameKind::err) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
      }
      return std::optional<detail::NatsFrame>{**parsed};
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               deadline - std::chrono::steady_clock::now())
                               .count();
    if (remaining <= 0) {
      return std::optional<detail::NatsFrame>{};
    }
    const auto budget = static_cast<int>(remaining < 50 ? remaining : 50);
    const auto received = connection.read_into(reader, budget);
    if (!received.has_value()) {
      return std::unexpected(received.error());
    }
  }
}

}  // namespace

auto build_job_consumer_request(const JudgeJobConsumerOptions& options) -> Result<JetStreamApiRequest> {
  if (auto valid = validate_consumer_options(options); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto payload = std::string{"{\"stream_name\":"};
  append_json_string(payload, options.stream);
  payload += ",\"config\":{\"durable_name\":";
  append_json_string(payload, options.durable);
  payload += ",\"deliver_policy\":\"all\",\"ack_policy\":\"explicit\",\"ack_wait\":";
  payload += std::to_string(options.ack_wait_ms * 1'000'000LL);
  payload += ",\"max_deliver\":";
  payload += std::to_string(options.max_deliver);
  payload += ",\"max_ack_pending\":";
  payload += std::to_string(options.max_ack_pending);
  payload += ",\"replay_policy\":\"instant\",\"filter_subject\":";
  append_json_string(payload, options.filter_subject);
  payload += "}}";
  auto subject = std::string{"$JS.API.CONSUMER.DURABLE.CREATE."};
  subject += options.stream;
  subject += '.';
  subject += options.durable;
  return JetStreamApiRequest{.subject = std::move(subject), .payload = std::move(payload)};
}

struct JetStreamJobStream::Impl {
  Impl(NatsConfig input, JudgeJobConsumerOptions input_options)
      : config(std::move(input)), options(std::move(input_options)) {}

  auto request(std::string_view api_subject, std::string_view payload) -> Result<std::string> {
    if (auto written = connection.write_all(detail::encode_pub(api_subject, inbox, payload));
        !written.has_value()) {
      return std::unexpected(written.error());
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(REQUEST_TIMEOUT_MS);
    while (std::chrono::steady_clock::now() < deadline) {
      auto frame = read_message_frame(connection, reader, 250);
      if (!frame.has_value()) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value() || (*frame)->sid != INBOX_SID) {
        continue;
      }
      if ((*frame)->kind != detail::NatsFrameKind::msg &&
          (*frame)->kind != detail::NatsFrameKind::hmsg) {
        continue;
      }
      return (*frame)->payload;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "JetStream API request timed out"));
  }

  auto ensure_consumer() -> Result<void> {
    auto request_data = build_job_consumer_request(options);
    if (!request_data.has_value()) {
      return std::unexpected(request_data.error());
    }
    auto response = request(request_data->subject, request_data->payload);
    if (!response.has_value()) {
      return std::unexpected(response.error());
    }
    if (response->find("\"error\"") == std::string::npos) {
      return {};
    }
    const auto exists = response->find("already exists") != std::string::npos ||
                        response->find("10148") != std::string::npos ||
                        response->find("consumer name already in use") != std::string::npos;
    if (!exists) {
      return std::unexpected(Error::make(
          ErrorCode::unavailable, "JetStream consumer create refused: " + response->substr(0, 200)));
    }
    return {};
  }

  auto connect() -> Result<void> {
    if (auto handshaked = detail::connect_and_handshake(config, connection, reader);
        !handshaked.has_value()) {
      return std::unexpected(handshaked.error());
    }
    inbox = detail::make_inbox();
    auto subscribed = connection.write_all(detail::encode_sub(inbox, INBOX_SID));
    if (!subscribed.has_value()) {
      connection.close();
      return std::unexpected(subscribed.error());
    }
    if (auto ensured = ensure_consumer(); !ensured.has_value()) {
      connection.close();
      return std::unexpected(ensured.error());
    }
    connected = true;
    return {};
  }

  auto pull_message() -> Result<std::optional<detail::NatsFrame>> {
    const auto body = "{\"batch\":1,\"expires\":" +
                      std::to_string(static_cast<std::int64_t>(options.pull_expires_ms) * 1'000'000LL) +
                      ",\"no_wait\":false}";
    const auto subject = "$JS.API.CONSUMER.MSG.NEXT." + options.stream + "." + options.durable;
    auto written = connection.write_all(detail::encode_pub(subject, inbox, body));
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(options.pull_expires_ms + PULL_GRACE_MS);
    while (std::chrono::steady_clock::now() < deadline) {
      auto frame = read_message_frame(connection, reader, 250);
      if (!frame.has_value()) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value() || (*frame)->sid != INBOX_SID) {
        continue;
      }
      const auto& value = **frame;
      if (value.kind != detail::NatsFrameKind::msg && value.kind != detail::NatsFrameKind::hmsg) {
        continue;
      }
      if (value.status_code >= 300) {
        if (value.status_code == 404) {
          return std::optional<detail::NatsFrame>{};
        }
        continue;
      }
      if (value.reply.empty()) {
        continue;
      }
      return std::optional<detail::NatsFrame>{value};
    }
    return std::optional<detail::NatsFrame>{};
  }

  auto next_message() -> Result<std::optional<nsjail::StreamMessage>> {
    if (!connected) {
      if (auto reconnected = connect(); !reconnected.has_value()) {
        return std::unexpected(reconnected.error());
      }
    }
    auto pulled = pull_message();
    if (!pulled.has_value()) {
      connected = false;
      return std::unexpected(pulled.error());
    }
    if (!pulled->has_value()) {
      return std::optional<nsjail::StreamMessage>{};
    }
    auto frame = std::move(**pulled);
    if (auto valid = validate_job_headers(frame.headers); !valid.has_value()) {
      std::fprintf(stderr, "cms_judge_worker: invalid judge job headers: %s\n",
                   valid.error().message.c_str());
      if (auto nacked = write_token(frame.reply, "-NAK"); !nacked.has_value()) {
        return std::optional<nsjail::StreamMessage>{};
      }
      return std::optional<nsjail::StreamMessage>{};
    }
    const auto delivery_count = delivery_count_from_reply(frame.reply);
    return std::optional<nsjail::StreamMessage>{nsjail::StreamMessage{
        .subject = std::move(frame.subject),
        .payload = bytes_to_payload(frame.payload),
        .ack_token = std::move(frame.reply),
        .delivery_count = delivery_count,
    }};
  }

  auto write_token(std::string_view ack_token, std::string_view token) -> Result<void> {
    if (ack_token.empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge job ack token is empty"));
    }
    auto written = connection.write_all(detail::encode_ack(ack_token, token));
    if (!written.has_value()) {
      connected = false;
      return std::unexpected(written.error());
    }
    return {};
  }

  NatsConfig config;
  JudgeJobConsumerOptions options;
  detail::NatsConnection connection;
  detail::NatsFrameReader reader;
  std::string inbox;
  bool connected{false};
  std::mutex mutex;
};

JetStreamJobStream::JetStreamJobStream(NatsConfig config, JudgeJobConsumerOptions options)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(options))) {}

JetStreamJobStream::~JetStreamJobStream() = default;

auto JetStreamJobStream::connect() -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->connect();
}

auto JetStreamJobStream::next_message() -> Result<std::optional<nsjail::StreamMessage>> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->next_message();
}

auto JetStreamJobStream::acknowledge(std::string_view ack_token) -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->write_token(ack_token, "+ACK");
}

auto JetStreamJobStream::extend_progress(std::string_view ack_token) -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->write_token(ack_token, "+WPI");
}

auto JetStreamJobStream::negative_acknowledge(std::string_view ack_token) -> Result<void> {
  return negative_acknowledge(ack_token, 0);
}

auto JetStreamJobStream::negative_acknowledge(std::string_view ack_token,
                                              std::int64_t delay_ms) -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  if (delay_ms > 0) {
    const auto payload =
        "-NAK {\"delay\":" + std::to_string(delay_ms * 1'000'000LL) + "}";
    return impl_->write_token(ack_token, payload);
  }
  return impl_->write_token(ack_token, "-NAK");
}

struct NatsEventPublisher::Impl {
  explicit Impl(NatsConfig input) : config(std::move(input)) {}

  auto pump() -> Result<void> {
    while (true) {
      auto received = connection.read_into(reader, 0);
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
      if (!*received) {
        break;
      }
    }
    while (auto parsed = reader.next()) {
      if (!parsed->has_value()) {
        return std::unexpected(parsed->error());
      }
      const auto& frame = **parsed;
      if (frame.kind == detail::NatsFrameKind::ping) {
        auto ponged = connection.write_all("PONG\r\n");
        if (!ponged.has_value()) {
          return std::unexpected(ponged.error());
        }
      } else if (frame.kind == detail::NatsFrameKind::err) {
        return std::unexpected(
            Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
      }
    }
    return {};
  }

  auto ensure_connected() -> Result<void> {
    if (connected) {
      if (auto pumped = pump(); pumped.has_value()) {
        return {};
      }
      connected = false;
      connection.close();
    }
    if (auto handshaked = detail::connect_and_handshake(config, connection, reader);
        !handshaked.has_value()) {
      return std::unexpected(handshaked.error());
    }
    connected = true;
    return {};
  }

  auto publish(const nsjail::PublishedEvent& event) -> Result<void> {
    auto encoded = detail::encode_hpub(event.subject, event.headers, payload_text(event.payload));
    if (!encoded.has_value()) {
      return std::unexpected(encoded.error());
    }
    if (auto ready = ensure_connected(); !ready.has_value()) {
      return std::unexpected(ready.error());
    }
    auto written = connection.write_all(*encoded);
    if (written.has_value()) {
      return {};
    }
    connected = false;
    connection.close();
    if (auto reconnected = ensure_connected(); !reconnected.has_value()) {
      return std::unexpected(reconnected.error());
    }
    auto retried = connection.write_all(*encoded);
    if (!retried.has_value()) {
      connected = false;
      connection.close();
      return std::unexpected(retried.error());
    }
    return {};
  }

  NatsConfig config;
  detail::NatsConnection connection;
  detail::NatsFrameReader reader;
  bool connected{false};
  std::mutex mutex;
};

NatsEventPublisher::NatsEventPublisher(NatsConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

NatsEventPublisher::~NatsEventPublisher() = default;

auto NatsEventPublisher::connect() -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->ensure_connected();
}

auto NatsEventPublisher::publish(const nsjail::PublishedEvent& event) -> Result<void> {
  const auto lock = std::lock_guard{impl_->mutex};
  return impl_->publish(event);
}

}  // namespace cms::judge::runtime
