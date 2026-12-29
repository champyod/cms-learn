#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/db/pg_pool.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/obs/observability.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>
#include <cms/rpc/status.hpp>
#include <cms/submission/event_stream.hpp>
#include <cms/submission/domain_events.hpp>
#include <cms/submission/judge_stream.hpp>
#include <cms/submission/nats_config.hpp>
#include <cms/submission/outbox_relay.hpp>
#include <cms/submission/s3_source_store.hpp>
#include <cms/submission/service.hpp>
#include <cms/submission/service_clients.hpp>
#include <cms/submission/submission_store.hpp>

namespace {

constexpr std::size_t SUBMISSION_POOL_CONNECTIONS = 25;
constexpr int RELAY_INTERVAL_MS = 250;
constexpr std::int64_t RELAY_BATCH_SIZE = 64;
constexpr int SHUTDOWN_DRAIN_MS = 100;
constexpr int SHUTDOWN_GRACE_MS = 3000;
constexpr int IDEMPOTENCY_PRUNE_INTERVAL_SECONDS = 3600;
constexpr std::string_view SUBMISSION_SERVICE_NAME = "submission";
constexpr std::string_view SUBMISSION_SERVICE_IDENTITY = "cms-submission";
constexpr std::string_view DEFAULT_INSTANCE = "default";

volatile std::sig_atomic_t g_signal_stop = 0;

void handle_signal(int) { g_signal_stop = 1; }

int fail(std::string_view message) {
  std::fprintf(stderr, "cms_submission: %s\n", std::string{message}.c_str());
  return 1;
}

auto allowed_peer_sans() -> std::vector<std::string> {
  return {"cms-gateway", "cms-control", "cms-generator", "cms-classroom"};
}

class StoreOwnerResolver final : public cms::submission::SubmissionOwnerResolver {
 public:
  explicit StoreOwnerResolver(cms::submission::SubmissionStore& store) : store_(&store) {}

  [[nodiscard]] auto owner_of(std::string_view submission_id) const -> cms::Result<std::string> override {
    return store_->submission_owner(submission_id);
  }

 private:
  cms::submission::SubmissionStore* store_;
};

class StoreDiagnostics final : public cms::submission::DiagnosticsVisibility {
 public:
  explicit StoreDiagnostics(cms::submission::SubmissionStore& store) : store_(&store) {}

  [[nodiscard]] auto expose_full_test_diagnostics(std::string_view submission_id) const
      -> cms::Result<bool> override {
    return store_->diagnostics_exposed(submission_id);
  }

 private:
  cms::submission::SubmissionStore* store_;
};

auto make_service_actor() -> cms::authz::ActorContext {
  auto actor = cms::authz::ActorContext{};
  actor.principal_id = std::string{SUBMISSION_SERVICE_IDENTITY};
  actor.kind = cms::authz::ActorKind::service;
  actor.service_name = std::string{SUBMISSION_SERVICE_NAME};
  actor.effective_caps.grant(cms::authz::Capability::submission_read);
  actor.effective_caps.grant(cms::authz::Capability::submission_grade);
  return actor;
}

auto client_mtls_config(const cms::rpc::RuntimeConfig& config) -> cms::rpc::MtlsConfig {
  auto mtls = cms::rpc::MtlsConfig{};
  mtls.cert_path = config.mtls_cert_file;
  mtls.key_path = config.mtls_key_file;
  mtls.ca_bundle_path = config.mtls_ca_file;
  mtls.identity = std::string{SUBMISSION_SERVICE_IDENTITY};
  mtls.refresh_interval_seconds = 600;
  return mtls;
}

auto make_service_channel(const cms::rpc::RuntimeConfig& config, std::string_view service,
                          std::string_view endpoint_key, std::string_view endpoint)
    -> cms::Result<std::shared_ptr<grpc::Channel>> {
  auto target = cms::rpc::endpoint_to_target(endpoint);
  if (!target.has_value()) {
    return std::unexpected(cms::Error::make(
        target.error().code, std::string{endpoint_key} + ": " + target.error().message));
  }
  auto channel_config = cms::rpc::ChannelConfig{};
  channel_config.target = *target;
  channel_config.mtls = client_mtls_config(config);
  channel_config.expected_peer_san = "cms-" + std::string{service};
  channel_config.target_service = std::string{service};
  return cms::rpc::make_channel(channel_config);
}

struct PartitionedResources {
  std::shared_ptr<cms::db::PgPool> pool;
  std::unique_ptr<cms::submission::S3SourceObjectStore> source_store;
  std::unique_ptr<cms::bus::NatsJetStreamClient> nats_client;
  cms::submission::NatsConfig nats_config;
};

auto open_storage(const cms::rpc::RuntimeConfig& config) -> cms::Result<PartitionedResources> {
  auto pool_config = cms::rpc::load_pg_pool_config(config, false, SUBMISSION_POOL_CONNECTIONS,
                                                   "cms-submission");
  if (!pool_config.has_value()) {
    return std::unexpected(pool_config.error());
  }
  auto pool = cms::db::PgPool::create(*pool_config);
  if (!pool.has_value()) {
    return std::unexpected(pool.error());
  }
  auto s3_config = cms::submission::load_s3_source_store_config();
  if (!s3_config.has_value()) {
    return std::unexpected(s3_config.error());
  }
  auto nats_config = cms::submission::load_nats_config_from_env();
  if (!nats_config.has_value()) {
    return std::unexpected(nats_config.error());
  }
  const auto client_config = cms::submission::to_nats_client_config(*nats_config);
  if (auto valid = cms::bus::validate_nats_client_config(client_config); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto nats_client = std::make_unique<cms::bus::NatsJetStreamClient>(client_config);
  return PartitionedResources{
      .pool = *pool,
      .source_store = std::make_unique<cms::submission::S3SourceObjectStore>(*s3_config),
      .nats_client = std::move(nats_client),
      .nats_config = *nats_config,
  };
}

auto prune_idempotency(cms::db::PgPool& pool) -> void {
  auto connection = pool.acquire();
  if (!connection.has_value()) {
    return;
  }
  auto pruned = connection->exec("DELETE FROM idempotency_keys WHERE expires_at <= now()");
  if (!pruned.has_value()) {
    std::fprintf(stderr, "cms_submission: idempotency prune failed: %s\n",
                 pruned.error().message.c_str());
  }
}

auto relay_loop(cms::db::PgPool& pool, cms::bus::BusPublisher& publisher,
                const std::atomic<bool>& stop) -> void {
  auto last_prune = std::chrono::steady_clock::now();
  while (!stop.load()) {
    const auto report =
        cms::submission::relay_outbox_once(pool, publisher,
                                           cms::submission::OutboxRelayConfig{
                                               .batch_size = static_cast<std::int32_t>(RELAY_BATCH_SIZE)});
    if (!report.has_value()) {
      std::fprintf(stderr, "cms_submission: outbox relay failed: %s\n",
                   report.error().message.c_str());
    }
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - last_prune).count() >=
        IDEMPOTENCY_PRUNE_INTERVAL_SECONDS) {
      last_prune = now;
      prune_idempotency(pool);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(RELAY_INTERVAL_MS));
  }
}

auto make_consumer_handler(cms::submission::EventIngest& ingest,
                           cms::submission::SubmissionStore& store,
                           cms::submission::JudgeEventStreamHub& hub,
                           const cms::authz::ActorContext& ingest_actor)
    -> cms::bus::DomainEventConsumer::Handler {
  return [&ingest, &store, &hub, ingest_actor](
             const cms::bus::NatsMessage& message) -> cms::Result<void> {
    const auto payload = std::span<const std::byte>{
        reinterpret_cast<const std::byte*>(message.payload.data()), message.payload.size()};
    auto outcome = ingest.ingest(ingest_actor, message.subject, payload);
    if (!outcome.has_value()) {
      return std::unexpected(outcome.error());
    }
    if (outcome->ignored || outcome->event.run_id.empty()) {
      return {};
    }
    auto applied = store.apply_judge_event(ingest_actor, outcome->event, outcome->event.request_id,
                                           outcome->event.traceparent);
    if (!applied.has_value()) {
      return std::unexpected(applied.error());
    }
    hub.publish(outcome->event);
    return {};
  };
}

auto instance_name() -> std::string {
  const auto* raw = std::getenv("CMS_INSTANCE_ID");
  return raw == nullptr || raw[0] == '\0' ? std::string{DEFAULT_INSTANCE} : std::string{raw};
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    return fail("libsodium initialization failed");
  }
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);
  std::signal(SIGPIPE, SIG_IGN);

  const auto runtime = cms::rpc::load_runtime_config(
      cms::rpc::RuntimeConfigLoadOptions{.require_database_url = true});
  if (!runtime.has_value()) {
    return fail(runtime.error().message);
  }
  if (runtime->service != SUBMISSION_SERVICE_NAME) {
    return fail("CMS_SERVICE must be submission");
  }
  if (runtime->auth_endpoint.empty()) {
    return fail("CMS_AUTH_ENDPOINT is required for assertion verification and minting");
  }
  if (runtime->bank_endpoint.empty()) {
    return fail("CMS_BANK_ENDPOINT is required to fetch task grading inputs");
  }
  if (runtime->classroom_endpoint.empty()) {
    return fail("CMS_CLASSROOM_ENDPOINT is required to evaluate submission eligibility");
  }
  auto resources = open_storage(*runtime);
  if (!resources.has_value()) {
    return fail(resources.error().message);
  }

  auto auth_channel =
      make_service_channel(*runtime, "auth", "CMS_AUTH_ENDPOINT", runtime->auth_endpoint);
  if (!auth_channel.has_value()) {
    return fail(auth_channel.error().message);
  }
  auto bank_channel =
      make_service_channel(*runtime, "bank", "CMS_BANK_ENDPOINT", runtime->bank_endpoint);
  if (!bank_channel.has_value()) {
    return fail(bank_channel.error().message);
  }
  auto classroom_channel = make_service_channel(*runtime, "classroom", "CMS_CLASSROOM_ENDPOINT",
                                                runtime->classroom_endpoint);
  if (!classroom_channel.has_value()) {
    return fail(classroom_channel.error().message);
  }

  auto key_source = std::make_shared<cms::rpc::JwksKeySource>(
      cms::rpc::JwksKeySource::Options{.auth_channel = *auth_channel});
  auto assertion_provider = std::make_shared<cms::rpc::AuthAssertionProvider>(
      cms::rpc::AuthAssertionProvider::Options{.auth_channel = *auth_channel, .ttl_seconds = 60});
  auto bank_source = cms::submission::GrpcBankGradingSource{*bank_channel, assertion_provider};
  auto classroom_source =
      cms::submission::GrpcClassroomEligibilitySource{*classroom_channel, assertion_provider};

  auto store = cms::submission::SubmissionStore{*resources->pool, *resources->source_store};
  auto hub = cms::submission::JudgeEventStreamHub{};
  auto owner_resolver = StoreOwnerResolver{store};
  auto diagnostics = StoreDiagnostics{store};
  auto broker = cms::submission::SseBroker{owner_resolver};
  auto ingest = cms::submission::EventIngest{broker, diagnostics};
  const auto ingest_actor = make_service_actor();
  const auto event_actor = cms::submission::submission_event_actor();
  auto service =
      cms::submission::SubmissionServiceImpl{store, *resources->source_store, bank_source,
                                             classroom_source, hub};

  auto started_exporter = cms::obs::start_otlp_http_exporter_from_env("submission");
  if (!started_exporter.has_value()) {
    return fail(started_exporter.error().message);
  }
  const auto& exporter = *started_exporter;

  auto server_mtls = cms::rpc::MtlsConfig{};
  server_mtls.cert_path = runtime->mtls_cert_file;
  server_mtls.key_path = runtime->mtls_key_file;
  server_mtls.ca_bundle_path = runtime->mtls_ca_file;
  server_mtls.identity = runtime->mtls_identity;
  server_mtls.refresh_interval_seconds = 600;
  server_mtls.allowed_peer_sans = allowed_peer_sans();
  if (auto valid = cms::rpc::validate_mtls_config(server_mtls); !valid.has_value()) {
    return fail(valid.error().message);
  }
  auto rpc_config = cms::rpc::RpcServerConfig{};
  rpc_config.listen_addr = runtime->listen_addr;
  rpc_config.service_name = std::string{SUBMISSION_SERVICE_NAME};
  rpc_config.mtls = server_mtls;
  rpc_config.assertion_issuer = runtime->assertion_issuer;
  rpc_config.allowed_peer_sans = allowed_peer_sans();
  rpc_config.key_source = key_source;
  rpc_config.exporter = exporter;
  auto rpc_server = cms::rpc::RpcServer{rpc_config};
  rpc_server.register_service(&service);
  auto started = rpc_server.start();
  if (!started.has_value()) {
    return fail(started.error().message);
  }
  auto& running = *started;

  std::atomic<bool> stop{false};
  auto judge_consumer = cms::bus::DomainEventConsumer{
      *resources->nats_client, *resources->nats_client,
      cms::submission::submission_judge_event_consumer_options(),
      make_consumer_handler(ingest, store, hub, ingest_actor)};
  auto domain_consumer = cms::bus::DomainEventConsumer{
      *resources->nats_client, *resources->nats_client,
      cms::submission::submission_domain_consumer_options(),
      [&store, &resources, event_actor](const cms::bus::NatsMessage& message) {
        return cms::submission::handle_submission_domain_event(
            store, *resources->source_store, event_actor, message);
      }};
  auto live_config = cms::submission::SubmissionLiveConfig{};
  auto control_consumer = cms::bus::DomainEventConsumer{
      *resources->nats_client, *resources->nats_client,
      cms::submission::submission_control_consumer_options(instance_name()),
      [&live_config](const cms::bus::NatsMessage& message) {
        return cms::submission::handle_submission_control_event(live_config, message);
      }};
  auto judge_thread = std::thread([&judge_consumer]() {
    static_cast<void>(judge_consumer.run());
  });
  auto domain_thread = std::thread([&domain_consumer]() {
    static_cast<void>(domain_consumer.run());
  });
  auto control_thread = std::thread([&control_consumer]() {
    static_cast<void>(control_consumer.run());
  });
  std::thread relay_thread([&resources, &stop]() {
    relay_loop(*resources->pool, *resources->nats_client, stop);
  });

  while (!g_signal_stop) {
    std::this_thread::sleep_for(std::chrono::milliseconds(SHUTDOWN_DRAIN_MS));
  }
  stop.store(true);
  hub.close_all();
  judge_consumer.stop();
  domain_consumer.stop();
  control_consumer.stop();
  running->Shutdown(std::chrono::system_clock::now() +
                    std::chrono::milliseconds(SHUTDOWN_GRACE_MS));
  judge_thread.join();
  domain_thread.join();
  control_thread.join();
  relay_thread.join();
  cms::obs::stop_otlp_http_exporter(exporter);
  resources->pool->shutdown();
  return 0;
}
