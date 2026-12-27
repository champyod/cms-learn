#include <cms/submission/nats_transport.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <cms/judge/wire_protocol.hpp>

#include "nats_socket.hpp"

namespace cms::submission {
namespace {

constexpr int HANDSHAKE_TIMEOUT_MS = 5000;
constexpr int REQUEST_TIMEOUT_MS = 5000;
constexpr int RECONNECT_DELAY_MS = 250;
constexpr std::size_t RANDOM_HEX_BYTES = 12;
constexpr int PULL_BATCH_CAP = 64;
constexpr std::size_t MAX_DLQ_REASON_BYTES = 2048;

auto header_value(const std::vector<std::pair<std::string, std::string>>& headers,
                  std::string_view name) -> std::string {
  for (const auto& [key, value] : headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

auto delivery_count_from_reply(std::string_view reply) noexcept -> std::int32_t {
  constexpr std::string_view PREFIX = "$JS.ACK.";
  if (!reply.starts_with(PREFIX)) {
    return 1;
  }
  auto rest = reply.substr(PREFIX.size());
  for (int token_index = 0;; ++token_index) {
    const auto dot = rest.find('.');
    const auto token = dot == std::string_view::npos ? rest : rest.substr(0, dot);
    if (token_index == 2) {
      auto delivered = 0;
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

auto sleep_interruptible(const std::atomic<bool>& stop, int milliseconds) -> void {
  for (int elapsed = 0; elapsed < milliseconds && !stop.load(); elapsed += 25) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
}

auto bytes_to_string(std::span<const std::uint8_t> bytes) -> std::string {
  return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

auto make_inbox() -> std::string {
  static std::atomic<std::uint64_t> counter{1};
  const auto seed = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto state = seed ^ (counter.fetch_add(1) * 0x9e3779b97f4a7c15ULL);
  auto out = std::string{"_INBOX.cms-sub."};
  constexpr std::string_view HEX = "0123456789abcdef";
  for (std::size_t i = 0; i < RANDOM_HEX_BYTES; ++i) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    out.push_back(HEX[static_cast<std::size_t>((state >> 59U) & 0x0FU)]);
  }
  return out;
}

}  // namespace

struct NatsBusPublisher::Impl {
  explicit Impl(NatsConfig input) : config(std::move(input)) {}

  auto handshake() -> Result<void> {
    connection.close();
    reader = NatsFrameReader{};
    if (auto connected = connection.connect(config); !connected.has_value()) {
      return std::unexpected(connected.error());
    }
    auto saw_info = false;
    auto sent_connect = false;
    auto saw_pong = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(HANDSHAKE_TIMEOUT_MS);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto received = connection.read_into(reader, 200);
      if (!received.has_value()) {
        connection.close();
        return std::unexpected(received.error());
      }
      while (auto parsed = reader.next()) {
        if (!parsed->has_value()) {
          connection.close();
          return std::unexpected(parsed->error());
        }
        const auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::info && !sent_connect) {
          saw_info = true;
          if (config.tls) {
            if (auto upgraded = connection.upgrade_tls(config); !upgraded.has_value()) {
              connection.close();
              return std::unexpected(upgraded.error());
            }
          }
          auto written = connection.write_all(encode_connect(config) + "PING\r\n");
          if (!written.has_value()) {
            connection.close();
            return std::unexpected(written.error());
          }
          sent_connect = true;
        } else if (frame.kind == NatsFrameKind::ping) {
          auto written = connection.write_all("PONG\r\n");
          if (!written.has_value()) {
            connection.close();
            return std::unexpected(written.error());
          }
        } else if (frame.kind == NatsFrameKind::pong) {
          saw_pong = true;
        } else if (frame.kind == NatsFrameKind::err) {
          connection.close();
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "NATS handshake refused: " + frame.text));
        }
        if (saw_info && saw_pong) {
          return {};
        }
      }
      (void)received;
    }
    connection.close();
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS handshake timed out"));
  }

  auto pump_locked(int timeout_ms) -> Result<void> {
    auto first = true;
    while (true) {
      const auto received = connection.read_into(reader, first ? timeout_ms : 0);
      first = false;
      if (!received.has_value()) {
        connection.close();
        return std::unexpected(received.error());
      }
      if (!*received) {
        return {};
      }
      while (auto parsed = reader.next()) {
        if (!parsed->has_value()) {
          connection.close();
          return std::unexpected(parsed->error());
        }
        const auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::ping) {
          auto written = connection.write_all("PONG\r\n");
          if (!written.has_value()) {
            connection.close();
            return std::unexpected(written.error());
          }
        } else if (frame.kind == NatsFrameKind::err) {
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
        }
      }
    }
  }

  NatsConfig config;
  detail::NatsConnection connection;
  NatsFrameReader reader;
  std::mutex mutex;
  bool ready{false};
};

NatsBusPublisher::NatsBusPublisher(NatsConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}

NatsBusPublisher::~NatsBusPublisher() = default;

auto NatsBusPublisher::publish(std::string_view subject,
                               std::span<const std::pair<std::string, std::string>> headers,
                               std::span<const std::uint8_t> payload) -> Result<void> {
  auto encoded = encode_hpub(subject, headers, bytes_to_string(payload));
  if (!encoded.has_value()) {
    return std::unexpected(encoded.error());
  }
  const auto lock = std::lock_guard{impl_->mutex};
  if (!impl_->ready) {
    if (auto handshaked = impl_->handshake(); !handshaked.has_value()) {
      return std::unexpected(handshaked.error());
    }
    impl_->ready = true;
  }
  if (auto pumped = impl_->pump_locked(0); !pumped.has_value()) {
    impl_->ready = false;
  }
  if (auto written = impl_->connection.write_all(*encoded); !written.has_value()) {
    impl_->ready = false;
    if (auto handshaked = impl_->handshake(); !handshaked.has_value()) {
      return std::unexpected(handshaked.error());
    }
    if (auto retried = impl_->connection.write_all(*encoded); !retried.has_value()) {
      impl_->connection.close();
      return std::unexpected(retried.error());
    }
    impl_->ready = true;
  }
  if (auto pumped = impl_->pump_locked(0); !pumped.has_value()) {
    impl_->ready = false;
    return std::unexpected(pumped.error());
  }
  return {};
}

struct NatsJudgeEventConsumer::Impl {
  Impl(NatsConfig input, Options input_options, Handler input_handler)
      : config(std::move(input)),
        options(std::move(input_options)),
        handler(std::move(input_handler)),
        inbox(make_inbox()) {}

  auto send_pong() -> Result<void> {
    auto written = connection.write_all("PONG\r\n");
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    return {};
  }

  auto read_frame(int timeout_ms) -> Result<std::optional<NatsFrame>> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
      while (auto parsed = reader.next()) {
        if (!parsed->has_value()) {
          return std::unexpected(parsed->error());
        }
        const auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::ping) {
          if (auto ponged = send_pong(); !ponged.has_value()) {
            return std::unexpected(ponged.error());
          }
          continue;
        }
        if (frame.kind == NatsFrameKind::err) {
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
        }
        return std::optional<NatsFrame>{**parsed};
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        return std::optional<NatsFrame>{};
      }
      const auto budget = static_cast<int>(remaining < 50 ? remaining : 50);
      const auto received = connection.read_into(reader, budget);
      if (!received.has_value()) {
        return std::unexpected(received.error());
      }
    }
  }

  auto handshake() -> Result<void> {
    connection.close();
    reader = NatsFrameReader{};
    inbox = make_inbox();
    consumer_ready = false;
    if (auto connected = connection.connect(config); !connected.has_value()) {
      return std::unexpected(connected.error());
    }
    auto saw_info = false;
    auto sent_connect = false;
    auto saw_pong = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(HANDSHAKE_TIMEOUT_MS);
    while (std::chrono::steady_clock::now() < deadline && !(saw_info && saw_pong)) {
      auto frame = read_frame(200);
      if (!frame.has_value()) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      if ((*frame)->kind == NatsFrameKind::info && !sent_connect) {
        saw_info = true;
        if (config.tls) {
          if (auto upgraded = connection.upgrade_tls(config); !upgraded.has_value()) {
            connection.close();
            return std::unexpected(upgraded.error());
          }
        }
        auto written = connection.write_all(encode_connect(config) + "PING\r\n");
        if (!written.has_value()) {
          return std::unexpected(written.error());
        }
        sent_connect = true;
      } else if ((*frame)->kind == NatsFrameKind::pong) {
        saw_pong = true;
      }
    }
    if (!(saw_info && saw_pong)) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "NATS handshake timed out"));
    }
    auto subscribed = connection.write_all(encode_sub(inbox, "1"));
    if (!subscribed.has_value()) {
      return std::unexpected(subscribed.error());
    }
    return {};
  }

  auto request(std::string_view api_subject, std::string_view payload) -> Result<NatsMessage> {
    auto written = connection.write_all(encode_pub(api_subject, inbox, payload));
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(REQUEST_TIMEOUT_MS);
    while (std::chrono::steady_clock::now() < deadline) {
      auto frame = read_frame(250);
      if (!frame.has_value()) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      const auto& value = **frame;
      if (value.kind != NatsFrameKind::msg && value.kind != NatsFrameKind::hmsg) {
        continue;
      }
      if (value.sid != "1") {
        continue;
      }
      return NatsMessage{
          .subject = value.subject,
          .reply_subject = value.reply,
          .headers = value.headers,
          .payload = std::vector<std::uint8_t>(value.payload.begin(), value.payload.end()),
      };
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS request timed out"));
  }

  auto create_consumer() -> Result<void> {
    const auto create_request = build_consumer_create_request(
        options.stream, options.durable, options.filter_subject, options.max_deliver);
    auto response = request(create_request.subject, create_request.payload);
    if (!response.has_value()) {
      return std::unexpected(response.error());
    }
    const auto text = bytes_to_string(response->payload);
    if (text.find("\"error\"") != std::string::npos) {
      const auto exists = text.find("already exists") != std::string::npos ||
                          text.find("10148") != std::string::npos ||
                          text.find("consumer name already in use") != std::string::npos;
      if (!exists) {
        return std::unexpected(Error::make(
            ErrorCode::unavailable, "JetStream consumer create refused: " + text.substr(0, 200)));
      }
    }
    return {};
  }

  auto publish_dead_letter(const NatsMessage& message, std::int32_t delivery_count,
                           const Error& failure) -> Result<void> {
    const auto message_id = header_value(message.headers, "Nats-Msg-Id");
    const auto request_id = header_value(message.headers, "x-request-id");
    const auto traceparent = header_value(message.headers, "traceparent");
    const auto source_type = header_value(message.headers, "x-cms-proto-type");
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const auto envelope = DeadLetterEnvelope{
        .original_stream = options.stream,
        .original_subject = message.subject,
        .original_proto_type = source_type.empty() ? std::string{"cms.v1.JudgeEvent"} : source_type,
        .original_msg_id = message_id,
        .original_payload_bytes = std::string{reinterpret_cast<const char*>(message.payload.data()), message.payload.size()},
        .failure_reason =
            cms::judge::wire::truncate_utf8(failure.message, MAX_DLQ_REASON_BYTES),
        .delivery_count = delivery_count,
        .request_id = request_id,
        .traceparent = traceparent,
        .dead_lettered_at_ms = now_ms,
    };
    const auto payload = encode_dead_letter_envelope(envelope);
    const auto dlq_id =
        message_id.empty() ? "dlq:" + std::to_string(now_ms) : "dlq:" + message_id;
    const auto headers = std::vector<std::pair<std::string, std::string>>{
        {"Nats-Msg-Id", dlq_id},
        {"traceparent", traceparent},
        {"x-request-id", request_id.empty() ? std::string{"cms-submission-dlq"} : request_id},
        {"x-cms-proto-type", std::string{DEAD_LETTER_PROTO_TYPE}},
    };
    auto encoded = encode_hpub(options.dlq_subject, headers, payload);
    if (!encoded.has_value()) {
      return std::unexpected(encoded.error());
    }
    auto written = connection.write_all(*encoded);
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    return {};
  }

  auto acknowledge(const std::string& reply, std::string_view token) -> Result<void> {
    if (reply.empty()) {
      return {};
    }
    auto written = connection.write_all(encode_ack(reply, token));
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    return {};
  }

  auto handle_message(const NatsFrame& frame) -> Result<void> {
    auto message = NatsMessage{
        .subject = frame.subject,
        .reply_subject = frame.reply,
        .headers = frame.headers,
        .payload = std::vector<std::uint8_t>(frame.payload.begin(), frame.payload.end()),
    };
    const auto delivery_count = delivery_count_from_reply(message.reply_subject);
    auto outcome = Result<void>{};
    try {
      outcome = handler(message);
    } catch (...) {
      outcome = std::unexpected(Error::make(ErrorCode::internal, "judge event handler threw"));
    }
    if (outcome.has_value()) {
      return acknowledge(message.reply_subject, "+ACK");
    }
    const bool poison = outcome.error().code == ErrorCode::invalid_argument ||
                        outcome.error().code == ErrorCode::not_found ||
                        delivery_count >= options.max_deliver;
    if (!poison) {
      return acknowledge(message.reply_subject, "-NAK");
    }
    auto dead_lettered = publish_dead_letter(message, delivery_count, outcome.error());
    if (!dead_lettered.has_value()) {
      return std::unexpected(dead_lettered.error());
    }
    return acknowledge(message.reply_subject, "+ACK");
  }

  auto pull_once() -> Result<void> {
    const auto batch = static_cast<int>(options.batch_size > static_cast<std::size_t>(PULL_BATCH_CAP)
                                           ? static_cast<std::size_t>(PULL_BATCH_CAP)
                                           : options.batch_size);
    const auto payload = "{\"batch\":" + std::to_string(batch) + ",\"expires\":" +
                         std::to_string(static_cast<std::int64_t>(options.pull_expires_ms) * 1'000'000LL) +
                         ",\"no_wait\":false}";
    const auto subject =
        "$JS.API.CONSUMER.MSG.NEXT." + options.stream + "." + options.durable;
    auto written = connection.write_all(encode_pub(subject, inbox, payload));
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    auto processed = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(options.pull_expires_ms + 500);
    while (!stop.load() && processed < batch &&
           std::chrono::steady_clock::now() < deadline) {
      auto frame = read_frame(250);
      if (!frame.has_value()) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      const auto& value = **frame;
      if (value.kind != NatsFrameKind::msg && value.kind != NatsFrameKind::hmsg) {
        continue;
      }
      if (value.sid != "1" || value.status_code >= 300) {
        continue;
      }
      if (value.reply.empty()) {
        continue;
      }
      auto handled = handle_message(value);
      if (!handled.has_value()) {
        return std::unexpected(handled.error());
      }
      ++processed;
    }
    return {};
  }

  NatsConfig config;
  Options options;
  Handler handler;
  std::atomic<bool> stop{false};
  detail::NatsConnection connection;
  NatsFrameReader reader;
  std::string inbox;
  bool consumer_ready{false};
};

NatsJudgeEventConsumer::NatsJudgeEventConsumer(NatsConfig config, Options options, Handler handler)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(options), std::move(handler))) {}

NatsJudgeEventConsumer::~NatsJudgeEventConsumer() { stop(); }

void NatsJudgeEventConsumer::stop() { impl_->stop.store(true); }

auto NatsJudgeEventConsumer::run() -> Result<void> {
  while (!impl_->stop.load()) {
    auto handshaked = impl_->handshake();
    if (!handshaked.has_value()) {
      std::fprintf(stderr, "cms_submission: nats handshake failed: %s\n",
                   handshaked.error().message.c_str());
      sleep_interruptible(impl_->stop, RECONNECT_DELAY_MS);
      continue;
    }
    auto created = impl_->create_consumer();
    if (!created.has_value()) {
      std::fprintf(stderr, "cms_submission: nats consumer create failed: %s\n",
                   created.error().message.c_str());
      impl_->connection.close();
      sleep_interruptible(impl_->stop, RECONNECT_DELAY_MS * 2);
      continue;
    }
    impl_->consumer_ready = true;
    while (!impl_->stop.load()) {
      auto pulled = impl_->pull_once();
      if (!pulled.has_value()) {
        std::fprintf(stderr, "cms_submission: nats pull failed: %s\n",
                     pulled.error().message.c_str());
        impl_->connection.close();
        break;
      }
    }
    sleep_interruptible(impl_->stop, RECONNECT_DELAY_MS);
  }
  impl_->connection.close();
  return {};
}

}  // namespace cms::submission
