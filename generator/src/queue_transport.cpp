#include "queue_transport.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <poll.h>
#include <libpq-fe.h>

#include <cms/db/pg_pool.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/generate/claim.hpp>
#include <cms/generate/wire.hpp>
#include <cms/rpc/config.hpp>

#include "nats_client_config.hpp"

namespace cms::generate {
namespace {

constexpr std::string_view QUEUE_APP_NAME = "cms-generator-queue";
constexpr int WAKE_TIMEOUT_MS = 250;
constexpr std::int64_t DEADLINE_HORIZON_MS = 6LL * 24LL * 60LL * 60LL * 1000LL;

auto now_ms() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto connection_for(const std::shared_ptr<cms::db::PgPool>& pool)
    -> Result<cms::db::PgConnection> {
  auto leased = pool->acquire();
  if (!leased) {
    return std::unexpected(leased.error());
  }
  return std::move(*leased);
}

auto job_id_from(const WireMessage& message) -> std::int64_t {
  constexpr std::string_view PREFIX = "pg:";
  if (!message.reply_subject.starts_with(PREFIX)) {
    return 0;
  }
  const auto suffix = std::string_view{message.reply_subject}.substr(PREFIX.size());
  auto id = std::int64_t{0};
  const auto parsed = std::from_chars(suffix.data(), suffix.data() + suffix.size(), id);
  return parsed.ec == std::errc{} && parsed.ptr == suffix.data() + suffix.size() ? id : 0;
}

auto open_pool(const ModelConfig& config, const cms::db::PgPool* shared)
    -> Result<std::shared_ptr<cms::db::PgPool>>;

/// @brief Dedicated LISTEN connection; owns one pooled lease for its lifetime.
class WakeListener {
 public:
  explicit WakeListener(std::shared_ptr<cms::db::PgPool> pool) : pool_(std::move(pool)) {}
  ~WakeListener() { close(); }

  auto open() -> Result<void> {
    auto leased = connection_for(pool_);
    if (!leased) {
      return std::unexpected(leased.error());
    }
    connection_.emplace(std::move(*leased));
    if (auto listened = connection_->exec("LISTEN generator_wake"); !listened) {
      return std::unexpected(listened.error());
    }
    return {};
  }

  void close() {
    if (connection_.has_value()) {
      (void)connection_->exec("UNLISTEN *");
      connection_.reset();
    }
  }

  auto wait(const std::atomic<bool>& stop, int timeout_ms) -> Result<std::optional<std::string>> {
    if (!connection_.has_value()) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "the wake listener is not listening"));
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{timeout_ms};
    while (!stop.load()) {
      auto* raw = connection_->raw();
      if (raw == nullptr) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "the wake listener lost its connection"));
      }
      const auto fd = PQsocket(raw);
      if (fd < 0) {
        return std::unexpected(Error::make(ErrorCode::unavailable, "the wake listener has no socket"));
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      const auto slice = static_cast<int>(remaining > 100 ? 100 : (remaining < 0 ? 0 : remaining));
      pollfd descriptor{fd, POLLIN, 0};
      const auto ready = ::poll(&descriptor, 1, slice);
      if (ready > 0 &&
          (static_cast<unsigned short>(descriptor.revents) & static_cast<unsigned short>(POLLIN)) !=
              0) {
        if (PQconsumeInput(raw) != 1) {
          return std::unexpected(Error::make(ErrorCode::unavailable, "the wake listener read failed"));
        }
        auto payloads = std::optional<std::string>{};
        while (auto* notify = PQnotifies(raw)) {
          payloads = std::string{notify->relname} + ":" + std::string{notify->extra};
          PQfreemem(notify);
        }
        if (payloads.has_value()) {
          return payloads;
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return std::optional<std::string>{};
      }
    }
    return std::optional<std::string>{};
  }

 private:
  std::shared_ptr<cms::db::PgPool> pool_;
  std::optional<cms::db::PgConnection> connection_;
};

class PostgresJobStream final : public MessageStream {
 public:
  PostgresJobStream(std::shared_ptr<cms::db::PgPool> pool, std::string worker)
      : pool_(std::move(pool)), worker_(std::move(worker)), wake_(pool_) {}

  auto open() -> Result<void> { return wake_.open(); }

  auto next() -> Result<std::optional<WireMessage>> override {
    while (!stop_.load()) {
      {
        auto leased = connection_for(pool_);
        if (!leased) {
          return std::unexpected(leased.error());
        }
        auto claimed = claim_job_excluding(*leased, worker_, CLAIM_LEASE, deferred_);
        if (!claimed) {
          return std::unexpected(claimed.error());
        }
        if (claimed->has_value()) {
          return std::optional<WireMessage>{message_for(**claimed)};
        }
      }
      auto woke = wake_.wait(stop_, WAKE_TIMEOUT_MS);
      if (!woke) {
        return std::unexpected(woke.error());
      }
      if (woke->has_value() && woke->value().find("finish") != std::string::npos) {
        deferred_.clear();
      }
    }
    return std::optional<WireMessage>{};
  }

  auto acknowledge(const WireMessage&) -> Result<void> override { return {}; }

  auto nack(const WireMessage& message) -> Result<void> override {
    const auto job_id = job_id_from(message);
    if (job_id <= 0) {
      return {};
    }
    auto leased = connection_for(pool_);
    if (!leased) {
      return std::unexpected(leased.error());
    }
    const auto released = release_claim(*leased, job_id, worker_);
    if (!released) {
      return std::unexpected(released.error());
    }
    if (*released) {
      deferred_.push_back(job_id);
    }
    return {};
  }

  auto in_progress(const WireMessage&) -> Result<void> override { return {}; }

  void interrupt() override { stop_.store(true); }

 private:
  static auto message_for(const JobClaim& claim) -> WireMessage {
    const auto enqueued = now_ms();
    const auto command = GeneratorJobCommand{
        .idempotency_key = "pg-" + std::to_string(claim.id),
        .job_id = claim.id,
        .task_id = claim.task_id,
        .task_version = claim.task_version,
        .request_id = "generator-queue",
        .traceparent = "00-00000000000000000000000000000001-0000000000000001-01",
        .deadline_unix_ms = enqueued + DEADLINE_HORIZON_MS,
        .enqueued_unix_ms = enqueued,
    };
    return WireMessage{.subject = std::string{GENERATOR_JOB_SUBJECT},
                       .headers = {},
                       .payload = encode_generator_job_command(command),
                       .reply_subject = "pg:" + std::to_string(claim.id)};
  }

  std::shared_ptr<cms::db::PgPool> pool_;
  std::string worker_;
  WakeListener wake_;
  std::vector<std::int64_t> deferred_;
  std::atomic<bool> stop_{false};
};

class IdleStream final : public MessageStream {
 public:
  auto next() -> Result<std::optional<WireMessage>> override {
    return std::optional<WireMessage>{};
  }
  auto acknowledge(const WireMessage&) -> Result<void> override { return {}; }
  auto nack(const WireMessage&) -> Result<void> override { return {}; }
  auto in_progress(const WireMessage&) -> Result<void> override { return {}; }
  void interrupt() override {}
};

class PostgresQueueTransport final : public GeneratorTransport {
 public:
  PostgresQueueTransport(const ModelConfig& config, const cms::db::PgPool* shared_pool,
                         std::string worker, std::unique_ptr<cms::bus::NatsJetStreamClient> nats)
      : config_(config), shared_pool_(shared_pool), worker_(std::move(worker)), nats_(std::move(nats)) {}

  auto subscribe_jobs() -> Result<std::unique_ptr<MessageStream>> override {
    if (worker_.empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the Postgres queue needs a worker name for its lease"));
    }
    if (pool_ == nullptr) {
      if (shared_pool_ != nullptr) {
        pool_ = std::shared_ptr<cms::db::PgPool>{const_cast<cms::db::PgPool*>(shared_pool_),
                                                 [](cms::db::PgPool*) {}};
      } else {
        auto opened = open_pool(config_, nullptr);
        if (!opened) {
          return std::unexpected(opened.error());
        }
        pool_ = std::move(*opened);
      }
    }
    auto stream = std::make_unique<PostgresJobStream>(pool_, worker_);
    if (auto opened = stream->open(); !opened) {
      return std::unexpected(opened.error());
    }
    return std::unique_ptr<MessageStream>{std::move(stream)};
  }

  auto subscribe_cancels() -> Result<std::unique_ptr<MessageStream>> override {
    return std::unique_ptr<MessageStream>{std::make_unique<IdleStream>()};
  }

  auto publish(const WireMessage& message) -> Result<void> override {
    if (nats_ == nullptr) {
      return {};
    }
    return nats_->publish(
        message.subject,
        std::span<const std::pair<std::string, std::string>>{message.headers},
        std::span<const std::uint8_t>{message.payload});
  }

 private:
  ModelConfig config_;
  const cms::db::PgPool* shared_pool_{nullptr};
  std::shared_ptr<cms::db::PgPool> pool_;
  std::string worker_;
  std::unique_ptr<cms::bus::NatsJetStreamClient> nats_;
};

auto open_pool(const ModelConfig& config, const cms::db::PgPool* shared)
    -> Result<std::shared_ptr<cms::db::PgPool>> {
  if (shared != nullptr) {
    return std::shared_ptr<cms::db::PgPool>{const_cast<cms::db::PgPool*>(shared),
                                            [](cms::db::PgPool*) {}};
  }
  auto pool_config = cms::rpc::make_pg_pool_config(config.database_url, 2, QUEUE_APP_NAME);
  if (!pool_config) {
    return std::unexpected(pool_config.error());
  }
  auto pool = cms::db::PgPool::create(*pool_config);
  if (!pool) {
    return std::unexpected(pool.error());
  }
  return *pool;
}

}  // namespace

auto make_queue_transport(const ModelConfig& config, std::string worker,
                          const cms::db::PgPool* shared_pool)
    -> Result<std::unique_ptr<GeneratorTransport>> {
  if (config.database_url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "DATABASE_URL names no database for the generator queue"));
  }
  auto nats_config = make_nats_client_config(config);
  if (!nats_config) {
    return std::unexpected(nats_config.error());
  }
  auto nats = std::make_unique<cms::bus::NatsJetStreamClient>(*nats_config);
  return std::unique_ptr<GeneratorTransport>{std::make_unique<PostgresQueueTransport>(
      config, shared_pool, std::move(worker), std::move(nats))};
}

}  // namespace cms::generate
