#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <stop_token>
#include <thread>

#include <sodium.h>

#include <cms/auth/auth_config.hpp>
#include <cms/auth/account_cli.hpp>
#include <cms/auth/auth_grpc_service.hpp>
#include <cms/auth/challenge_store.hpp>
#include <cms/auth/oidc_client.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/server.hpp>

#include "outbox_relay.hpp"
#include "otlp_runtime.hpp"

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_signal(int /*signal_number*/) { g_stop_requested = 1; }

auto fail(std::string_view message) -> int {
  std::cerr << "cms_auth: " << message << '\n';
  return 1;
}

auto bootstrap_signing_key(cms::db::PgPool& pool, const cms::auth::AuthServiceConfig& config)
    -> cms::Result<void> {
  auto conn = pool.acquire();
  if (!conn) {
    return std::unexpected(conn.error());
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx) {
    return std::unexpected(tx.error());
  }
  auto key = cms::auth::ensure_signing_key(*tx, config.sealer, config.flow.signing_kid);
  if (!key) {
    return std::unexpected(key.error());
  }
  return tx->commit();
}

void prune_expired_challenge_rows(cms::db::PgPool& pool) {
  auto conn = pool.acquire();
  if (!conn) {
    std::cerr << "cms_auth: challenge prune connection error: " << conn.error().message << '\n';
    return;
  }
  auto tx = cms::db::PgTransaction::begin(*conn);
  if (!tx) {
    std::cerr << "cms_auth: challenge prune transaction error: " << tx.error().message << '\n';
    return;
  }
  auto pruned = cms::auth::prune_expired_auth_rows(*tx);
  if (!pruned) {
    std::cerr << "cms_auth: challenge prune error: " << pruned.error().message << '\n';
    (void)tx->rollback();
    return;
  }
  if (auto committed = tx->commit(); !committed) {
    std::cerr << "cms_auth: challenge prune commit error: " << committed.error().message << '\n';
  }
}

constexpr std::int64_t PRUNE_INTERVAL_SECONDS = 60;
constexpr std::int64_t SHUTDOWN_GRACE_SECONDS = 10;

void prune_loop(cms::db::PgPool& pool, const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    for (int tick = 0; tick < 300 && !stop.stop_requested(); ++tick) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (stop.stop_requested()) {
      break;
    }
    prune_expired_challenge_rows(pool);
  }
}

void relay_loop(cms::bus::OutboxRelay& relay, const cms::bus::OutboxStoreAdapter& adapter,
                std::int32_t batch_size, std::int32_t poll_interval_ms,
                const std::shared_ptr<cms::obs::OtlpHttpExporter>& exporter,
                const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(poll_interval_ms);
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (stop.stop_requested()) {
      break;
    }
    const auto started = cms::auth::now_unix_nanos();
    auto report = relay.relay_batch(adapter, batch_size);
    const auto finished = cms::auth::now_unix_nanos();
    if (exporter && (report ? report->claimed > 0 : true)) {
      cms::auth::record_operation_span(*exporter, "auth.outbox_relay", started, finished,
                                       report.has_value());
    }
    if (!report) {
      std::cerr << "cms_auth: outbox relay error: " << report.error().message << '\n';
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (sodium_init() < 0) {
    return fail("libsodium initialization failed");
  }
  if (argc > 1) {
    return cms::auth::run_account_cli(argc, argv);
  }
  auto config = cms::auth::load_auth_service_config();
  if (!config) {
    return fail("configuration error: " + config.error().message);
  }
  auto relay_config = cms::auth::load_outbox_relay_config();
  if (!relay_config) {
    return fail("outbox relay configuration error: " + relay_config.error().message);
  }
  auto otlp_result = cms::auth::build_otlp_exporter("auth");
  if (!otlp_result) {
    return fail("OTLP configuration error: " + otlp_result.error().message);
  }
  const auto& exporter = *otlp_result;
  if (exporter) {
    exporter->start();
    cms::auth::record_startup_span(*exporter, "auth");
  }
  auto pool_config = cms::rpc::load_pg_pool_config(config->runtime, false,
                                                   config->db_max_connections, "cms_auth");
  if (!pool_config) {
    return fail("database configuration error: " + pool_config.error().message);
  }
  auto pool = cms::db::PgPool::create(*pool_config);
  if (!pool) {
    return fail("database pool error: " + pool.error().message);
  }
  if (auto bootstrapped = bootstrap_signing_key(**pool, *config); !bootstrapped) {
    return fail("signing key bootstrap error: " + bootstrapped.error().message);
  }

  cms::rpc::MtlsConfig mtls;
  mtls.cert_path = config->runtime.mtls_cert_file;
  mtls.key_path = config->runtime.mtls_key_file;
  mtls.ca_bundle_path = config->runtime.mtls_ca_file;
  mtls.identity = config->runtime.mtls_identity;
  mtls.refresh_interval_seconds = 600;

  cms::rpc::RpcServerConfig server_config;
  server_config.listen_addr = config->runtime.listen_addr;
  server_config.service_name = "auth";
  server_config.mtls = mtls;
  server_config.assertion_issuer = config->flow.assertion_issuer;
  server_config.allowed_peer_sans = config->allowed_peer_sans;
  server_config.extra_exempt_methods = {"/cms.v1.AuthService/CreateAccount",
                                        "/cms.v1.AuthService/ListAccounts"};
  server_config.key_source = std::make_shared<cms::auth::DbAssertionKeySource>(*pool);
  server_config.exporter = exporter;

  cms::auth::AuthGrpcService service(*config, *pool);
  cms::rpc::RpcServer server(server_config);
  server.register_service(&service);
  auto running = server.start();
  if (!running) {
    return fail("gRPC server error: " + running.error().message);
  }
  cms::bus::NatsJetStreamClient nats_client{relay_config->nats};
  cms::bus::OutboxRelay outbox_relay{nats_client, relay_config->policy};
  auto outbox_adapter =
      cms::auth::make_outbox_store_adapter(*pool, cms::auth::AUTH_OUTBOX_STREAM);

  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);
  std::cout << "cms_auth: listening on " << config->runtime.listen_addr << " (port "
            << server.bound_port() << ")\n"
            << std::flush;
  std::jthread prune_thread([&pool](const std::stop_token& stop) { prune_loop(**pool, stop); });
  std::jthread relay_thread([&outbox_relay, &outbox_adapter, &relay_config, exporter](
                                const std::stop_token& stop) {
    relay_loop(outbox_relay, outbox_adapter, relay_config->batch_size,
               relay_config->poll_interval_ms, exporter, stop);
  });
  while (g_stop_requested == 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  // Abort in-flight OIDC HTTP transfers, stop the prune worker, then drain RPCs with a bounded
  // deadline: pending RPCs are forcefully terminated once the grace window expires.
  cms::auth::request_oidc_shutdown();
  prune_thread.request_stop();
  prune_thread.join();
  relay_thread.request_stop();
  relay_thread.join();
  const auto deadline =
      std::chrono::system_clock::now() + std::chrono::seconds(SHUTDOWN_GRACE_SECONDS);
  (*running)->Shutdown(deadline);
  if (exporter) {
    exporter->stop();
    cms::auth::log_otlp_stats(*exporter, "cms_auth");
  }
  return 0;
}
