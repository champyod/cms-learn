#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include <sodium.h>

#include <cms/bank/task_bank.hpp>
#include <cms/bank/cache.hpp>
#include <cms/bank/event_mesh.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/obs/observability.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>

#include "bank_service.hpp"

namespace {

constexpr std::size_t BANK_POOL_MAX_CONNECTIONS = 20;
constexpr std::int32_t MTLS_REFRESH_SECONDS = 600;
constexpr std::int32_t SHUTDOWN_GRACE_SECONDS = 5;
constexpr int RELAY_INTERVAL_MS = 250;
constexpr std::int32_t RELAY_BATCH_SIZE = 64;

std::atomic<bool> g_stop_requested{false};

void handle_termination_signal(int /*signum*/) { g_stop_requested.store(true); }

auto build_mtls_config(const cms::rpc::RuntimeConfig& runtime) -> cms::rpc::MtlsConfig {
  cms::rpc::MtlsConfig mtls;
  mtls.cert_path = runtime.mtls_cert_file;
  mtls.key_path = runtime.mtls_key_file;
  mtls.ca_bundle_path = runtime.mtls_ca_file;
  mtls.identity = runtime.mtls_identity;
  mtls.refresh_interval_seconds = MTLS_REFRESH_SECONDS;
  return mtls;
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::fprintf(stderr, "cms_bank: libsodium initialization failed\n");
    return 1;
  }
  auto runtime = cms::rpc::load_runtime_config(
      cms::rpc::RuntimeConfigLoadOptions{.require_database_url = true});
  if (!runtime.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", runtime.error().message.c_str());
    return 1;
  }
  auto pool_config =
      cms::rpc::make_pg_pool_config(runtime->database_url, BANK_POOL_MAX_CONNECTIONS, "cms-bank");
  if (!pool_config.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", pool_config.error().message.c_str());
    return 1;
  }
  auto pool = cms::db::PgPool::create(*pool_config);
  if (!pool.has_value()) {
    std::fprintf(stderr, "cms_bank: database pool failed: %s\n",
                 pool.error().message.c_str());
    return 1;
  }
  auto auth_endpoint = cms::rpc::service_endpoint(*runtime, "auth");
  if (!auth_endpoint.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", auth_endpoint.error().message.c_str());
    return 1;
  }
  auto auth_target = cms::rpc::endpoint_to_target(*auth_endpoint);
  if (!auth_target.has_value()) {
    std::fprintf(stderr, "cms_bank: CMS_AUTH_ENDPOINT: %s\n",
                 auth_target.error().message.c_str());
    return 1;
  }
  const auto mtls = build_mtls_config(*runtime);
  auto auth_channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = *auth_target,
      .mtls = mtls,
      .expected_peer_san = cms::rpc::peer_san_for_service("auth"),
      .target_service = "auth",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  if (!auth_channel.has_value()) {
    std::fprintf(stderr, "cms_bank: auth JWKS channel failed: %s\n",
                 auth_channel.error().message.c_str());
    return 1;
  }
  auto key_source = std::make_shared<cms::rpc::JwksKeySource>(
      cms::rpc::JwksKeySource::Options{.auth_channel = *auth_channel});

  auto valkey_config = cms::bank::load_bank_valkey_config_from_env();
  if (!valkey_config.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", valkey_config.error().message.c_str());
    return 1;
  }
  auto cache = std::make_shared<cms::bank::BankCache>(*valkey_config);
  auto nats_config = cms::bank::load_bank_nats_config_from_env();
  if (!nats_config.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", nats_config.error().message.c_str());
    return 1;
  }
  auto nats_client = std::make_shared<cms::bus::NatsJetStreamClient>(*nats_config);
  auto bank = std::make_shared<cms::bank::TaskBankService>(*pool);
  cms::bank::BankGrpcService service{bank, *pool, cache};

  auto started_exporter = cms::obs::start_otlp_http_exporter_from_env("bank");
  if (!started_exporter.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", started_exporter.error().message.c_str());
    return 1;
  }
  const auto& exporter = *started_exporter;

  cms::rpc::RpcServerConfig server_config;
  server_config.listen_addr = runtime->listen_addr;
  server_config.service_name = "bank";
  server_config.mtls = mtls;
  server_config.assertion_issuer = runtime->assertion_issuer;
  server_config.allowed_peer_sans = {
      std::string(cms::rpc::CALLER_GATEWAY_SAN),
      std::string(cms::rpc::CALLER_SUBMISSION_SAN),
      std::string(cms::rpc::CALLER_GENERATOR_SAN),
  };
  server_config.key_source = key_source;
  server_config.enable_health = true;
  server_config.exporter = exporter;
  cms::rpc::RpcServer rpc_server{server_config};
  rpc_server.register_service(&service);
  auto running_server = rpc_server.start();
  if (!running_server.has_value()) {
    std::fprintf(stderr, "cms_bank: %s\n", running_server.error().message.c_str());
    return 1;
  }

  std::signal(SIGINT, handle_termination_signal);
  std::signal(SIGTERM, handle_termination_signal);
  std::signal(SIGPIPE, SIG_IGN);
  auto live_config = cms::bank::BankLiveConfig{};
  auto domain_consumer = cms::bus::DomainEventConsumer{
      *nats_client, *nats_client, cms::bank::bank_domain_consumer_options(),
      [&pool, &cache](const cms::bus::NatsMessage& message) {
        return cms::bank::handle_bank_domain_event(**pool, cache.get(), message);
      }};
  auto control_consumer = cms::bus::DomainEventConsumer{
      *nats_client, *nats_client,
      cms::bank::bank_control_consumer_options(cms::bank::bank_instance_name()),
      [&live_config, &cache](const cms::bus::NatsMessage& message) {
        return cms::bank::handle_bank_control_event(live_config, cache.get(), message);
      }};
  auto domain_thread = std::thread([&domain_consumer]() {
    static_cast<void>(domain_consumer.run());
  });
  auto control_thread = std::thread([&control_consumer]() {
    static_cast<void>(control_consumer.run());
  });
  auto relay_thread = std::thread([&pool, &nats_client]() {
    while (!g_stop_requested.load()) {
      const auto report = cms::bank::bank_relay_outbox_once(**pool, *nats_client,
                                                            RELAY_BATCH_SIZE);
      if (!report.has_value()) {
        std::fprintf(stderr, "cms_bank: outbox relay failed: %s\n",
                     report.error().message.c_str());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(RELAY_INTERVAL_MS));
    }
  });
  std::printf("cms_bank: serving gRPC on %s (port %d)\n", runtime->listen_addr.c_str(),
              rpc_server.bound_port());
  std::fflush(stdout);

  while (!g_stop_requested.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  domain_consumer.stop();
  control_consumer.stop();
  (*running_server)->Shutdown(std::chrono::system_clock::now() +
                              std::chrono::seconds(SHUTDOWN_GRACE_SECONDS));
  domain_thread.join();
  control_thread.join();
  relay_thread.join();
  nats_client->close();
  cms::obs::stop_otlp_http_exporter(exporter);
  return 0;
}
