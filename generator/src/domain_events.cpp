#include <cms/generate/domain_events.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <cms/bus/nats_bus.hpp>
#include <cms/v1/auth.pb.h>

#include "nats_client_config.hpp"

namespace cms::generate {

auto erase_approvals_for_principal(cms::db::PgPool& pool, std::string_view principal_id)
    -> Result<std::size_t> {
  if (principal_id.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "principal_id is empty"));
  }
  auto connection = pool.acquire();
  if (!connection) {
    return std::unexpected(connection.error());
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::text(principal_id)};
  const auto rows =
      connection->exec_params("DELETE FROM generation_approvals WHERE approver_principal_id = $1::uuid",
                              params);
  if (!rows) {
    return std::unexpected(rows.error());
  }
  return static_cast<std::size_t>(rows->affected_rows());
}

struct GeneratorDomainConsumer::Impl {
  ModelConfig config;
  cms::db::PgPool* pool{nullptr};
  std::unique_ptr<cms::bus::NatsJetStreamClient> client;
  std::unique_ptr<cms::bus::DomainEventConsumer> consumer;
};

GeneratorDomainConsumer::GeneratorDomainConsumer(const ModelConfig& config, cms::db::PgPool& pool)
    : impl_(std::make_unique<Impl>()) {
  impl_->config = config;
  impl_->pool = &pool;
}

GeneratorDomainConsumer::~GeneratorDomainConsumer() = default;

auto GeneratorDomainConsumer::open() -> Result<void> {
  auto nats = make_nats_client_config(impl_->config);
  if (!nats) {
    return std::unexpected(nats.error());
  }
  impl_->client = std::make_unique<cms::bus::NatsJetStreamClient>(*nats);
  auto options = cms::bus::PullConsumerOptions{
      .stream = "CMS_DOMAIN_EVENTS",
      .durable = "domain-event-generator",
      .filter_subject = "cms.domain.>",
      .dlq_subject = "cms.dlq.domain.events",
      .max_deliver = 10,
      .ack_wait_ns = 30'000'000'000LL,
      .batch_size = 8,
      .pull_expires_ms = 500,
  };
  auto* pool = impl_->pool;
  auto handler = [pool](const cms::bus::NatsMessage& message) -> Result<void> {
    if (message.subject != ACCOUNT_CLOSED_SUBJECT) {
      return {};
    }
    auto event = cms::v1::AccountClosedEvent{};
    if (!event.ParseFromArray(message.payload.data(), static_cast<int>(message.payload.size()))) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "AccountClosedEvent payload is malformed"));
    }
    if (event.principal_id().empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "AccountClosedEvent names no principal"));
    }
    const auto erased = erase_approvals_for_principal(*pool, event.principal_id());
    if (!erased) {
      return std::unexpected(erased.error());
    }
    return {};
  };
  if (auto ensured = impl_->client->ensure_consumer(options); !ensured) {
    return std::unexpected(ensured.error());
  }
  impl_->consumer = std::make_unique<cms::bus::DomainEventConsumer>(
      *impl_->client, *impl_->client, std::move(options), std::move(handler));
  return {};
}

auto GeneratorDomainConsumer::run() -> Result<void> { return impl_->consumer->run(); }

void GeneratorDomainConsumer::stop() {
  if (impl_->consumer != nullptr) {
    impl_->consumer->stop();
  }
}

}  // namespace cms::generate
