#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sodium.h>

#include <cms/control/audit_ledger.hpp>
#include <cms/control/config_store.hpp>
#include <cms/control/idempotency.hpp>
#include <cms/control/secret_store.hpp>
#include <cms/control/uds_server.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>

#include "grpc_service.hpp"
#include "admin_mtls_service.hpp"
#include "event_mesh.hpp"
#include "key_material.hpp"
#include "otlp_runtime.hpp"
#include "outbox_relay.hpp"
#include "service_config.hpp"

namespace {

std::atomic<bool> g_stop_requested{false};

void handle_termination_signal(int /*signum*/) { g_stop_requested.store(true); }

[[nodiscard]] auto build_mtls_config(const cms::rpc::RuntimeConfig& runtime) -> cms::rpc::MtlsConfig {
  cms::rpc::MtlsConfig mtls;
  mtls.cert_path = runtime.mtls_cert_file;
  mtls.key_path = runtime.mtls_key_file;
  mtls.ca_bundle_path = runtime.mtls_ca_file;
  mtls.identity = runtime.mtls_identity;
  mtls.refresh_interval_seconds = 600;
  return mtls;
}

[[nodiscard]] auto build_health_provider(std::shared_ptr<cms::db::PgPool> app_pool,
                                         std::shared_ptr<cms::db::PgPool> audit_pool) {
  return [app_pool = std::move(app_pool), audit_pool = std::move(audit_pool)]()
             -> std::vector<cms::control::ServiceHealthEntry> {
    std::string detail = "ok";
    bool healthy = true;
    auto app_conn = app_pool->acquire();
    if (!app_conn.has_value() || !app_conn->ping()) {
      healthy = false;
      detail = "app database unavailable";
    }
    auto audit_conn = audit_pool->acquire();
    if (!audit_conn.has_value() || !audit_conn->ping()) {
      healthy = false;
      detail = healthy ? "audit writer database unavailable" : detail + "; audit writer database unavailable";
    }
    return std::vector<cms::control::ServiceHealthEntry>{
        cms::control::ServiceHealthEntry{
            .service_name = "control",
            .healthy = healthy,
            .detail = detail,
        },
    };
  };
}

void relay_loop(cms::bus::OutboxRelay& relay, const cms::bus::OutboxStoreAdapter& adapter,
                std::int32_t batch_size, std::int32_t poll_interval_ms,
                const std::shared_ptr<cms::obs::OtlpHttpExporter>& exporter,
                const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    const auto until =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(poll_interval_ms);
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (stop.stop_requested()) {
      break;
    }
    const auto started = cms::control::now_unix_nanos();
    auto report = relay.relay_batch(adapter, batch_size);
    const auto finished = cms::control::now_unix_nanos();
    if (exporter && (report ? report->claimed > 0 : true)) {
      cms::control::record_operation_span(*exporter, "control.outbox_relay", started, finished,
                                          report.has_value());
    }
    if (!report) {
      std::fprintf(stderr, "cms_control: outbox relay error: %s\n",
                   report.error().message.c_str());
    }
  }
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::fprintf(stderr, "cms_control: libsodium initialization failed\n");
    return 1;
  }
  auto config = cms::control::load_control_service_config();
  if (!config.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", config.error().message.c_str());
    return 1;
  }
  auto relay_config = cms::control::load_outbox_relay_config();
  if (!relay_config.has_value()) {
    std::fprintf(stderr, "cms_control: outbox relay configuration: %s\n",
                 relay_config.error().message.c_str());
    return 1;
  }
  auto otlp_result = cms::control::build_otlp_exporter("control");
  if (!otlp_result.has_value()) {
    std::fprintf(stderr, "cms_control: OTLP configuration: %s\n",
                 otlp_result.error().message.c_str());
    return 1;
  }
  const auto& exporter = *otlp_result;
  if (exporter) {
    exporter->start();
    cms::control::record_startup_span(*exporter, "control");
  }

  auto ring = cms::control::load_master_key_ring(config->runtime);
  if (!ring.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", ring.error().message.c_str());
    return 1;
  }
  auto checkpoint_key = cms::control::load_checkpoint_signing_key(config->runtime);
  if (!checkpoint_key.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", checkpoint_key.error().message.c_str());
    return 1;
  }

  auto app_pool_cfg = cms::rpc::make_pg_pool_config(config->runtime.database_url,
                                                    config->app_pool_max_connections, "cms-control");
  if (!app_pool_cfg.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", app_pool_cfg.error().message.c_str());
    return 1;
  }
  auto audit_pool_cfg = cms::rpc::make_pg_pool_config(config->audit_database_url,
                                                      config->audit_pool_max_connections,
                                                      "cms-control-audit");
  if (!audit_pool_cfg.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", audit_pool_cfg.error().message.c_str());
    return 1;
  }
  auto app_pool = cms::db::PgPool::create(*app_pool_cfg);
  if (!app_pool.has_value()) {
    std::fprintf(stderr, "cms_control: app database pool failed: %s\n",
                 app_pool.error().message.c_str());
    return 1;
  }
  auto audit_pool = cms::db::PgPool::create(*audit_pool_cfg);
  if (!audit_pool.has_value()) {
    std::fprintf(stderr, "cms_control: audit writer database pool failed: %s\n",
                 audit_pool.error().message.c_str());
    return 1;
  }

  cms::control::ConfigStore config_store{*app_pool};
  cms::control::SecretStore secret_store{*app_pool, *ring};
  cms::control::AuditLedger audit_ledger{*audit_pool, *app_pool};

  auto auth_endpoint = cms::rpc::service_endpoint(config->runtime, "auth");
  if (!auth_endpoint.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", auth_endpoint.error().message.c_str());
    return 1;
  }
  auto auth_target = cms::rpc::endpoint_to_target(*auth_endpoint);
  if (!auth_target.has_value()) {
    std::fprintf(stderr, "cms_control: CMS_AUTH_ENDPOINT: %s\n",
                 auth_target.error().message.c_str());
    return 1;
  }
  const auto mtls = build_mtls_config(config->runtime);
  auto auth_channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = *auth_target,
      .mtls = mtls,
      .expected_peer_san = cms::rpc::peer_san_for_service("auth"),
      .target_service = "auth",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  if (!auth_channel.has_value()) {
    std::fprintf(stderr, "cms_control: auth JWKS channel failed: %s\n",
                 auth_channel.error().message.c_str());
    return 1;
  }
  auto key_source = std::make_shared<cms::rpc::JwksKeySource>(
      cms::rpc::JwksKeySource::Options{.auth_channel = *auth_channel});

  const auto health_provider = build_health_provider(*app_pool, *audit_pool);

  cms::control::ControlServiceImpl grpc_service{
      config_store, secret_store, audit_ledger, *ring, checkpoint_key->keypair,
      checkpoint_key->key_id, health_provider};

  cms::control::UdsServerConfig uds_config;
  uds_config.socket_path = config->admin_socket_path;
  uds_config.allowed_uids = config->admin_allowed_uids;
  uds_config.allowed_gids = config->admin_allowed_gids;
  uds_config.timeout_ms = cms::control::DEFAULT_UDS_TIMEOUT_MS;
  uds_config.manage_parent_dir_mode = true;

  cms::control::UdsServerHandlers uds_handlers;
  uds_handlers.config_store = &config_store;
  uds_handlers.secret_store = &secret_store;
  uds_handlers.audit_ledger = &audit_ledger;
  uds_handlers.health_provider = health_provider;
  uds_handlers.rotate_seal_key =
      [&secret_store, &ring](const cms::authz::ActorContext& actor, std::string_view new_key_id,
                             std::string_view reason,
                             const cms::control::ConfigCallContext& context)
      -> cms::Result<cms::control::RotateSealResult> {
    if (!new_key_id.empty() && new_key_id != ring->primary_id()) {
      return std::unexpected(cms::Error::make(
          cms::ErrorCode::invalid_argument,
          "new_master_key_id must match the loaded primary seal key identifier"));
    }
    const std::string effective_reason =
        reason.empty() ? std::string{"seal key rotation"} : std::string{reason};
    return secret_store.rotate_seal_key(actor, *ring, effective_reason, context);
  };
  uds_handlers.create_checkpoint =
      [&audit_ledger, &checkpoint_key](const cms::authz::ActorContext& actor, std::int64_t up_to_seq,
                                       const cms::control::ConfigCallContext& context)
      -> cms::Result<cms::control::AuditCheckpoint> {
    return audit_ledger.create_checkpoint(actor, checkpoint_key->keypair, checkpoint_key->key_id,
                                          up_to_seq, context);
  };

  cms::control::UdsServer uds_server{uds_config, uds_handlers};
  if (auto bound = uds_server.bind_and_listen(); !bound.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", bound.error().message.c_str());
    return 1;
  }
  if (auto started = uds_server.start(); !started.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", started.error().message.c_str());
    return 1;
  }

  std::vector<std::string> admin_allowed_sans = config->admin_ops_ro_sans;
  admin_allowed_sans.insert(admin_allowed_sans.end(), config->admin_ops_admin_sans.begin(),
                            config->admin_ops_admin_sans.end());
  cms::control::AdminMtlsService admin_service{config->admin_ops_ro_sans,
                                               config->admin_ops_admin_sans, uds_handlers};
  cms::rpc::RpcServerConfig admin_server_config;
  admin_server_config.listen_addr = config->admin_mtls_listen_addr;
  admin_server_config.service_name = "admin_uds";
  admin_server_config.mtls = mtls;
  admin_server_config.allowed_peer_sans = admin_allowed_sans;
  admin_server_config.key_source = std::make_shared<cms::rpc::StaticKeySource>();
  admin_server_config.exporter = exporter;
  admin_server_config.extra_exempt_methods = cms::control::admin_uds_exempt_methods();
  admin_server_config.enable_health = false;
  admin_server_config.enable_reflection = false;
  cms::rpc::RpcServer admin_rpc_server{admin_server_config};
  admin_rpc_server.register_service(&admin_service);
  auto admin_running = admin_rpc_server.start();
  if (!admin_running.has_value()) {
    std::fprintf(stderr, "cms_control: admin mTLS server: %s\n",
                 admin_running.error().message.c_str());
    return 1;
  }

  cms::rpc::RpcServerConfig server_config;
  server_config.listen_addr = config->runtime.listen_addr;
  server_config.service_name = "control";
  server_config.mtls = mtls;
  server_config.assertion_issuer = config->runtime.assertion_issuer;
  server_config.allowed_peer_sans = {std::string(cms::rpc::CALLER_GATEWAY_SAN),
                                     std::string(cms::rpc::CALLER_GENERATOR_SAN)};
  server_config.key_source = key_source;
  server_config.exporter = exporter;
  server_config.enable_health = true;
  cms::rpc::RpcServer rpc_server{server_config};
  rpc_server.register_service(&grpc_service);
  auto running_server = rpc_server.start();
  if (!running_server.has_value()) {
    std::fprintf(stderr, "cms_control: %s\n", running_server.error().message.c_str());
    return 1;
  }
  cms::bus::NatsJetStreamClient nats_client{relay_config->nats};
  cms::bus::OutboxRelay outbox_relay{nats_client, relay_config->policy};
  auto outbox_adapter = cms::control::make_outbox_store_adapter(
      *app_pool, cms::control::CONTROL_OUTBOX_STREAM);
  cms::control::ControlLiveConfig live_config;
  auto domain_consumer = cms::bus::DomainEventConsumer{
      nats_client, nats_client, cms::control::control_domain_consumer_options(),
      [](const cms::bus::NatsMessage& message) {
        return cms::control::handle_control_domain_event(message);
      }};
  auto control_consumer = cms::bus::DomainEventConsumer{
      nats_client, nats_client,
      cms::control::control_control_consumer_options(cms::control::control_instance_name()),
      [&live_config](const cms::bus::NatsMessage& message) {
        return cms::control::handle_control_control_event(live_config, message);
      }};
  std::thread domain_thread{[&domain_consumer]() {
    static_cast<void>(domain_consumer.run());
  }};
  std::thread control_thread{[&control_consumer]() {
    static_cast<void>(control_consumer.run());
  }};

  std::signal(SIGINT, handle_termination_signal);
  std::signal(SIGTERM, handle_termination_signal);
  std::signal(SIGPIPE, SIG_IGN);

  std::printf("cms_control: serving gRPC on %s (port %d), admin mTLS on %s, and UDS %s\n",
              config->runtime.listen_addr.c_str(), rpc_server.bound_port(),
              config->admin_mtls_listen_addr.c_str(),
              config->admin_socket_path.c_str());
  std::fflush(stdout);

  std::mutex prune_mutex;
  std::condition_variable prune_wakeup;
  std::jthread relay_thread([&outbox_relay, &outbox_adapter, &relay_config, exporter](
                                const std::stop_token& stop) {
    relay_loop(outbox_relay, outbox_adapter, relay_config->batch_size,
               relay_config->poll_interval_ms, exporter, stop);
  });
  std::thread prune_thread{[&]() {
    auto next_run = std::chrono::steady_clock::now();
    while (true) {
      {
        std::unique_lock lock{prune_mutex};
        if (prune_wakeup.wait_until(lock, next_run,
                                    []() { return g_stop_requested.load(); })) {
          break;
        }
      }
      if (g_stop_requested.load()) {
        break;
      }
      auto pruned = cms::control::prune_expired_idempotency_keys(*app_pool);
      if (!pruned.has_value()) {
        std::fprintf(stderr, "cms_control: idempotency prune failed: %s\n",
                     pruned.error().message.c_str());
      }
      next_run += std::chrono::hours(1);
    }
  }};

  while (!g_stop_requested.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  {
    std::lock_guard lock{prune_mutex};
    prune_wakeup.notify_all();
  }
  domain_consumer.stop();
  control_consumer.stop();
  (*running_server)->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(10));
  (*admin_running)->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(10));
  relay_thread.request_stop();
  relay_thread.join();
  domain_thread.join();
  control_thread.join();
  nats_client.close();
  uds_server.stop();
  prune_thread.join();
  if (exporter) {
    exporter->stop();
    cms::control::log_otlp_stats(*exporter, "cms_control");
  }
  return 0;
}
