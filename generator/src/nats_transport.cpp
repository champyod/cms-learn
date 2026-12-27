#include "nats_transport.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <cms/generate/nats_wire.hpp>

#include "nats_socket.hpp"

namespace cms::generate {
namespace {

constexpr int HANDSHAKE_TIMEOUT_MS = 5000;
constexpr int REQUEST_TIMEOUT_MS = 5000;
constexpr int PULL_EXPIRES_MS = 250;
constexpr int PULL_READ_GRACE_MS = 500;
constexpr int READ_SLICE_MS = 50;
constexpr int RECONNECT_DELAY_MS = 250;
constexpr std::string_view INBOX_SID = "1";
constexpr std::string_view CONSUMER_EXISTS_MARK = "10148";
constexpr std::size_t RANDOM_HEX_BYTES = 12;
constexpr std::size_t MAX_REPLICA_BYTES = 48;
constexpr std::size_t MAX_ERROR_SNIPPET = 200;

auto bytes_to_string(std::span<const std::uint8_t> bytes) -> std::string {
  return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

auto make_inbox() -> std::string {
  static std::atomic<std::uint64_t> counter{1};
  const auto seed = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto state = seed ^ (counter.fetch_add(1) * 0x9e3779b97f4a7c15ULL);
  auto out = std::string{"_INBOX.cms-gen."};
  constexpr std::string_view HEX = "0123456789abcdef";
  for (std::size_t i = 0; i < RANDOM_HEX_BYTES; ++i) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    out.push_back(HEX[static_cast<std::size_t>((state >> 59U) & 0x0FU)]);
  }
  return out;
}

void sleep_interruptible(const std::atomic<bool>& stop, int milliseconds) {
  for (int elapsed = 0; elapsed < milliseconds && !stop.load(); elapsed += 25) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
}

auto sanitize_replica(std::string_view raw) -> std::string {
  auto out = std::string{};
  for (const char character : raw) {
    const bool keep = (character >= 'a' && character <= 'z') ||
                      (character >= 'A' && character <= 'Z') ||
                      (character >= '0' && character <= '9') || character == '-';
    if (out.size() < MAX_REPLICA_BYTES) {
      out.push_back(keep ? character : '-');
    }
  }
  return out.empty() ? std::string{"local"} : out;
}

auto replica_name() -> std::string {
  if (const char* configured = std::getenv("CMS_GENERATOR_REPLICA");
      configured != nullptr && configured[0] != '\0') {
    return sanitize_replica(configured);
  }
  auto host = std::array<char, 256>{};
  if (::gethostname(host.data(), host.size()) == 0 && host[0] != '\0') {
    return sanitize_replica(std::string_view{host.data()});
  }
  return "local";
}

auto error_snippet(std::string_view payload) -> std::string {
  return std::string{payload.substr(0, payload.size() < MAX_ERROR_SNIPPET ? payload.size()
                                                                          : MAX_ERROR_SNIPPET)};
}

auto has_consumer_exists_mark(std::string_view payload) -> bool {
  return payload.find("already exists") != std::string_view::npos ||
         payload.find(CONSUMER_EXISTS_MARK) != std::string_view::npos ||
         payload.find("consumer name already in use") != std::string_view::npos;
}

/// @brief One durable pull consumer: own connection, own inbox, and its pull/publish commands.
class JetStreamStream final : public MessageStream {
 public:
  JetStreamStream(NatsConfig config, JetStreamConsumerSpec spec)
      : config_(std::move(config)), spec_(std::move(spec)), inbox_(make_inbox()) {}

  ~JetStreamStream() override {
    stop_.store(true);
    const auto lock = std::lock_guard{write_mutex_};
    connection_.close();
  }

  auto open() -> Result<void> {
    auto opened = connect_and_prepare();
    if (!opened) {
      return std::unexpected(opened.error());
    }
    ready_ = true;
    return {};
  }

  auto next() -> Result<std::optional<WireMessage>> override {
    while (!stop_.load()) {
      if (!ready_) {
        if (auto opened = connect_and_prepare(); !opened) {
          sleep_interruptible(stop_, RECONNECT_DELAY_MS);
          continue;
        }
        ready_ = true;
      }
      auto pulled = pull_once();
      if (!pulled) {
        ready_ = false;
        close_locked();
        sleep_interruptible(stop_, RECONNECT_DELAY_MS);
        continue;
      }
      if (pulled->has_value()) {
        return pulled;
      }
    }
    return std::optional<WireMessage>{};
  }

  auto acknowledge(const WireMessage& message) -> Result<void> override {
    return send_token(message, "+ACK");
  }

  auto nack(const WireMessage& message) -> Result<void> override {
    return send_token(message, "-NAK");
  }

  auto in_progress(const WireMessage& message) -> Result<void> override {
    return send_token(message, "+WPI");
  }

  void interrupt() override { stop_.store(true); }

 private:
  auto write_command(std::string_view command) -> Result<void> {
    const auto lock = std::lock_guard{write_mutex_};
    return connection_.write_all(command);
  }

  auto close_locked() -> void {
    const auto lock = std::lock_guard{write_mutex_};
    connection_.close();
  }

  auto read_frame(int timeout_ms) -> Result<std::optional<NatsFrame>> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{timeout_ms};
    while (true) {
      while (auto parsed = reader_.next()) {
        if (!parsed->has_value()) {
          return std::unexpected(parsed->error());
        }
        const auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::ping) {
          if (auto ponged = write_command("PONG\r\n"); !ponged) {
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
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return std::optional<NatsFrame>{};
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
      const auto budget = static_cast<int>(remaining < READ_SLICE_MS ? remaining : READ_SLICE_MS);
      const auto received = connection_.read_into(reader_, budget);
      if (!received) {
        return std::unexpected(received.error());
      }
    }
  }

  auto handshake() -> Result<void> {
    {
      const auto lock = std::lock_guard{write_mutex_};
      if (auto connected = connection_.connect(config_); !connected) {
        return std::unexpected(connected.error());
      }
    }
    reader_ = NatsFrameReader{};
    auto saw_info = false;
    auto sent_connect = false;
    auto saw_pong = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{HANDSHAKE_TIMEOUT_MS};
    while (std::chrono::steady_clock::now() < deadline && !(saw_info && saw_pong)) {
      auto frame = read_frame(200);
      if (!frame) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      if ((*frame)->kind == NatsFrameKind::info && !sent_connect) {
        saw_info = true;
        if (config_.tls_enabled) {
          auto upgraded = [this]() -> Result<void> {
            const auto lock = std::lock_guard{write_mutex_};
            return connection_.start_tls(config_);
          }();
          if (!upgraded) {
            return std::unexpected(upgraded.error());
          }
        }
        if (auto written = write_command(encode_connect(config_) + "PING\r\n"); !written) {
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
    return {};
  }

  auto request(std::string_view api_subject, std::string_view payload) -> Result<std::string> {
    if (auto written = write_command(encode_pub(api_subject, inbox_, payload)); !written) {
      return std::unexpected(written.error());
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{REQUEST_TIMEOUT_MS};
    while (std::chrono::steady_clock::now() < deadline) {
      auto frame = read_frame(250);
      if (!frame) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      const auto& value = **frame;
      if ((value.kind != NatsFrameKind::msg && value.kind != NatsFrameKind::hmsg) ||
          value.sid != INBOX_SID || value.status_code >= 300) {
        continue;
      }
      return value.payload;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS request timed out"));
  }

  auto ensure_consumer() -> Result<void> {
    const auto info_subject =
        "$JS.API.CONSUMER.INFO." + spec_.stream + "." + spec_.durable;
    auto info = request(info_subject, "");
    if (info && info->find("\"error\"") == std::string::npos) {
      return {};
    }
    const auto create = build_consumer_create_request(spec_);
    auto created = request(create.subject, create.payload);
    if (!created) {
      return std::unexpected(created.error());
    }
    if (created->find("\"error\"") != std::string::npos && !has_consumer_exists_mark(*created)) {
      return std::unexpected(Error::make(
          ErrorCode::unavailable,
          "JetStream consumer " + spec_.stream + "/" + spec_.durable + " create refused: " +
              error_snippet(*created)));
    }
    return {};
  }

  auto connect_and_prepare() -> Result<void> {
    close_locked();
    reader_ = NatsFrameReader{};
    inbox_ = make_inbox();
    if (auto handshaked = handshake(); !handshaked) {
      return std::unexpected(handshaked.error());
    }
    if (auto subscribed = write_command(encode_sub(inbox_, INBOX_SID)); !subscribed) {
      return std::unexpected(subscribed.error());
    }
    return ensure_consumer();
  }

  auto pull_once() -> Result<std::optional<WireMessage>> {
    const auto payload = "{\"batch\":1,\"expires\":" +
                         std::to_string(static_cast<std::int64_t>(PULL_EXPIRES_MS) * 1'000'000LL) +
                         ",\"no_wait\":false}";
    const auto subject =
        "$JS.API.CONSUMER.MSG.NEXT." + spec_.stream + "." + spec_.durable;
    if (auto written = write_command(encode_pub(subject, inbox_, payload)); !written) {
      return std::unexpected(written.error());
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds{PULL_EXPIRES_MS + PULL_READ_GRACE_MS};
    while (!stop_.load() && std::chrono::steady_clock::now() < deadline) {
      auto frame = read_frame(100);
      if (!frame) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      const auto& value = **frame;
      if (value.kind != NatsFrameKind::msg && value.kind != NatsFrameKind::hmsg) {
        continue;
      }
      if (value.sid != INBOX_SID) {
        continue;
      }
      if (value.status_code >= 300 || value.reply.empty()) {
        return std::optional<WireMessage>{};
      }
      return std::optional<WireMessage>{WireMessage{
          .subject = value.subject,
          .headers = value.headers,
          .payload = std::vector<std::uint8_t>(value.payload.begin(), value.payload.end()),
          .reply_subject = value.reply,
      }};
    }
    return std::optional<WireMessage>{};
  }

  auto send_token(const WireMessage& message, std::string_view token) -> Result<void> {
    if (message.reply_subject.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS message carries no acknowledgement subject"));
    }
    return write_command(encode_ack(message.reply_subject, token));
  }

  NatsConfig config_;
  JetStreamConsumerSpec spec_;
  std::string inbox_;
  std::mutex write_mutex_;
  detail::NatsConnection connection_;
  NatsFrameReader reader_;
  std::atomic<bool> stop_{false};
  bool ready_{false};
};

/// @brief Dedicated publisher connection for dead-letter messages; serialized across daemon threads.
class NatsPublisher {
 public:
  explicit NatsPublisher(NatsConfig config) : config_(std::move(config)) {}

  auto publish(const WireMessage& message) -> Result<void> {
    auto encoded = encode_hpub(message.subject, message.headers, bytes_to_string(message.payload));
    if (!encoded) {
      return std::unexpected(encoded.error());
    }
    const auto lock = std::lock_guard{mutex_};
    for (int attempt = 0; attempt < 2; ++attempt) {
      if (!ready_) {
        if (auto handshaked = handshake_locked(); !handshaked) {
          close_locked();
          return std::unexpected(handshaked.error());
        }
        ready_ = true;
      }
      auto flushed = write_and_flush_locked(*encoded);
      if (flushed) {
        return {};
      }
      ready_ = false;
      close_locked();
      (void)flushed;
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS publish failed"));
  }

 private:
  auto close_locked() -> void { connection_.close(); }

  auto read_frame_locked(int timeout_ms) -> Result<std::optional<NatsFrame>> {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{timeout_ms};
    while (true) {
      while (auto parsed = reader_.next()) {
        if (!parsed->has_value()) {
          return std::unexpected(parsed->error());
        }
        const auto& frame = **parsed;
        if (frame.kind == NatsFrameKind::ping) {
          if (auto written = connection_.write_all("PONG\r\n"); !written) {
            return std::unexpected(written.error());
          }
          continue;
        }
        if (frame.kind == NatsFrameKind::err) {
          return std::unexpected(
              Error::make(ErrorCode::unavailable, "NATS server error: " + frame.text));
        }
        return std::optional<NatsFrame>{**parsed};
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return std::optional<NatsFrame>{};
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
      const auto budget = static_cast<int>(remaining < READ_SLICE_MS ? remaining : READ_SLICE_MS);
      const auto received = connection_.read_into(reader_, budget);
      if (!received) {
        return std::unexpected(received.error());
      }
    }
  }

  auto handshake_locked() -> Result<void> {
    reader_ = NatsFrameReader{};
    auto connected = connection_.connect(config_);
    if (!connected) {
      return std::unexpected(connected.error());
    }
    auto saw_info = false;
    auto sent_connect = false;
    auto saw_pong = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{HANDSHAKE_TIMEOUT_MS};
    while (std::chrono::steady_clock::now() < deadline && !(saw_info && saw_pong)) {
      auto frame = read_frame_locked(200);
      if (!frame) {
        return std::unexpected(frame.error());
      }
      if (!frame->has_value()) {
        continue;
      }
      if ((*frame)->kind == NatsFrameKind::info && !sent_connect) {
        saw_info = true;
        if (config_.tls_enabled) {
          if (auto upgraded = connection_.start_tls(config_); !upgraded) {
            return std::unexpected(upgraded.error());
          }
        }
        if (auto written = connection_.write_all(encode_connect(config_) + "PING\r\n"); !written) {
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
    return {};
  }

  auto write_and_flush_locked(std::string_view frame) -> Result<void> {
    auto command = std::string{frame};
    command += "PING\r\n";
    if (auto written = connection_.write_all(command); !written) {
      return std::unexpected(written.error());
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{REQUEST_TIMEOUT_MS};
    while (std::chrono::steady_clock::now() < deadline) {
      auto reply = read_frame_locked(250);
      if (!reply) {
        return std::unexpected(reply.error());
      }
      if (reply->has_value() && (*reply)->kind == NatsFrameKind::pong) {
        return {};
      }
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "NATS publish flush timed out"));
  }

  NatsConfig config_;
  detail::NatsConnection connection_;
  NatsFrameReader reader_;
  std::mutex mutex_;
  bool ready_{false};
};

class JetStreamTransport final : public GeneratorTransport {
 public:
  JetStreamTransport(NatsConfig config, std::string replica)
      : config_(std::move(config)), publisher_(config_), replica_(std::move(replica)) {}

  auto subscribe_jobs() -> Result<std::unique_ptr<MessageStream>> override {
    return make_stream(JetStreamConsumerSpec{
        .stream = std::string{GENERATOR_JOB_STREAM},
        .durable = "generator-daemon",
        .filter_subject = std::string{GENERATOR_JOB_SUBJECT},
        .deliver_policy = "all",
        .ack_wait_ns = 600'000'000'000LL,
        .max_deliver = 2,
        .max_ack_pending = 8,
    });
  }

  auto subscribe_cancels() -> Result<std::unique_ptr<MessageStream>> override {
    return make_stream(JetStreamConsumerSpec{
        .stream = std::string{GENERATOR_CANCEL_STREAM},
        .durable = "generator-cancel-" + replica_,
        .filter_subject = std::string{GENERATOR_CANCEL_SUBJECT_PREFIX} + "*",
        .deliver_policy = "new",
        .ack_wait_ns = 10'000'000'000LL,
        .max_deliver = 5,
        .max_ack_pending = 64,
    });
  }

  auto publish(const WireMessage& message) -> Result<void> override {
    return publisher_.publish(message);
  }

 private:
  auto make_stream(JetStreamConsumerSpec spec) -> Result<std::unique_ptr<MessageStream>> {
    auto stream = std::make_unique<JetStreamStream>(config_, std::move(spec));
    if (auto opened = stream->open(); !opened) {
      return std::unexpected(opened.error());
    }
    return std::unique_ptr<MessageStream>{std::move(stream)};
  }

  NatsConfig config_;
  NatsPublisher publisher_;
  std::string replica_;
};

}  // namespace

auto make_jetstream_transport(const ModelConfig& config)
    -> Result<std::unique_ptr<GeneratorTransport>> {
  auto nats = parse_nats_url(config.nats_url, "cms-generator-daemon");
  if (!nats) {
    return std::unexpected(nats.error());
  }
  nats->ca_file = config.nats_ca_file.empty() ? config.mtls_ca_file : config.nats_ca_file;
  nats->cert_file = config.mtls_cert_file;
  nats->key_file = config.mtls_key_file;
  nats->server_name = "nats";
  return std::unique_ptr<GeneratorTransport>{
      std::make_unique<JetStreamTransport>(*nats, replica_name())};
}

}  // namespace cms::generate
