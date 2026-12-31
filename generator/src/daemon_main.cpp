#include <cms/generate/config.hpp>
#include <cms/generate/daemon.hpp>
#include <cms/generate/daemon_config.hpp>
#include <cms/generate/domain_events.hpp>
#include <cms/generate/service.hpp>
#include <cms/generate/transport.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include <unistd.h>

#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>
#include <cms/obs/observability.hpp>

namespace {

constexpr int DAEMON_DONE = 0;
constexpr int DAEMON_FAILED = 1;
constexpr int CONFIG_REFUSED = 2;
constexpr auto SHUTDOWN_POLL = std::chrono::milliseconds{25};
constexpr auto RPC_SHUTDOWN_GRACE = std::chrono::seconds{5};

volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int) { g_stop = 1; }

auto fail(std::string_view message) -> int {
  std::fprintf(stderr, "cms-generate-daemon: %.*s\n", static_cast<int>(message.size()), message.data());
  return DAEMON_FAILED;
}

auto worker_identity() -> std::string {
  auto host = std::array<char, 256>{};
  if (::gethostname(host.data(), host.size()) != 0) {
    return "generator-daemon-" + std::to_string(::getpid());
  }
  return std::string{host.data()} + "-" + std::to_string(::getpid());
}

auto mtls_from(const cms::rpc::RuntimeConfig& runtime) -> cms::rpc::MtlsConfig {
  auto mtls = cms::rpc::MtlsConfig{};
  mtls.cert_path = runtime.mtls_cert_file;
  mtls.key_path = runtime.mtls_key_file;
  mtls.ca_bundle_path = runtime.mtls_ca_file;
  mtls.identity = runtime.mtls_identity;
  mtls.refresh_interval_seconds = 600;
  return mtls;
}

auto make_key_source(const cms::generate::ModelConfig& config)
    -> cms::Result<std::shared_ptr<cms::rpc::JwksKeySource>> {
  auto auth_endpoint = cms::rpc::service_endpoint(config.runtime, "auth");
  if (!auth_endpoint) {
    return std::unexpected(auth_endpoint.error());
  }
  auto target = cms::rpc::endpoint_to_target(*auth_endpoint);
  if (!target) {
    return std::unexpected(target.error());
  }
  auto channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = *target,
      .mtls = mtls_from(config.runtime),
      .expected_peer_san = cms::rpc::peer_san_for_service("auth"),
      .target_service = "auth",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  if (!channel) {
    return std::unexpected(channel.error());
  }
  return std::make_shared<cms::rpc::JwksKeySource>(
      cms::rpc::JwksKeySource::Options{.auth_channel = *channel});
}

auto run(const cms::generate::ModelConfig& model_config, const cms::generate::DaemonConfig& config,
         const std::string& worker_name) -> int {
  if (auto removed = cms::generate::remove_ready_marker(config.ready_file); !removed) {
    return fail(removed.error().message);
  }
  auto otlp = cms::obs::OtlpExporterConfig::from_env("generator");
  if (!otlp) {
    return fail(otlp.error().message);
  }
  auto exporter = std::shared_ptr<cms::obs::OtlpHttpExporter>{};
  if (otlp->has_value()) {
    exporter = std::make_shared<cms::obs::OtlpHttpExporter>(**otlp);
    exporter->start();
  }
  struct StopExporter {
    std::shared_ptr<cms::obs::OtlpHttpExporter> exporter;
    ~StopExporter() {
      if (exporter != nullptr) {
        exporter->stop();
      }
    }
  } stop_exporter{exporter};
  const auto control = cms::generate::make_control_client(model_config);
  if (!control) {
    return fail(control.error().message);
  }
  const auto bank = cms::generate::make_bank_client(model_config);
  if (!bank) {
    return fail(bank.error().message);
  }
  auto state = cms::generate::SqlJobStateStore::open(model_config.database_url,
                                                     config.db_max_connections);
  if (!state) {
    if (state.error().code == cms::ErrorCode::unavailable) {
      return fail("the database named by DATABASE_URL did not answer");
    }
    return fail(state.error().message);
  }
  const auto transport =
      cms::generate::make_generator_transport(model_config, worker_name, &state->pool());
  if (!transport) {
    return fail(transport.error().message);
  }
  auto key_source = make_key_source(model_config);
  if (!key_source) {
    return fail(key_source.error().message);
  }
  auto grpc_service = cms::generate::GeneratorService{state->pool()};
  auto server_config = cms::rpc::RpcServerConfig{};
  server_config.listen_addr = model_config.runtime.listen_addr;
  server_config.service_name = "generator";
  server_config.mtls = mtls_from(model_config.runtime);
  server_config.assertion_issuer = model_config.runtime.assertion_issuer;
  server_config.allowed_peer_sans = {std::string{cms::rpc::CALLER_GATEWAY_SAN}};
  server_config.key_source = *key_source;
  server_config.enable_health = true;
  server_config.exporter = exporter;
  auto rpc_server = cms::rpc::RpcServer{server_config};
  rpc_server.register_service(&grpc_service);
  auto running_server = rpc_server.start();
  if (!running_server) {
    return fail(running_server.error().message);
  }
  auto domain = cms::generate::GeneratorDomainConsumer{model_config, state->pool()};
  if (auto opened = domain.open(); !opened) {
    (void)(*running_server)->Shutdown(std::chrono::system_clock::now() + RPC_SHUTDOWN_GRACE);
    return fail(opened.error().message);
  }
  auto domain_thread = std::thread([&domain] { (void)domain.run(); });
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = {config.worker_path},
      .worker_name = worker_name,
      .cancel_grace = config.cancel_grace,
      .poll_interval = std::chrono::milliseconds{50},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = config.max_concurrent,
                                          .max_concurrent_jobs_per_org = config.max_concurrent_per_org,
                                          .max_llm_calls_per_org = config.max_llm_calls_per_org},
      .on_ready = [&config] {
        return cms::generate::write_ready_marker(config.ready_file);
      },
      .exporter = exporter.get()};
  auto daemon = cms::generate::GeneratorDaemon{**transport, **bank, *state, std::move(limits)};
  auto finished = std::atomic<bool>{false};
  auto watcher = std::thread([&daemon, &finished] {
    while (!finished.load() && g_stop == 0) {
      std::this_thread::sleep_for(SHUTDOWN_POLL);
    }
    if (g_stop != 0) {
      daemon.stop();
    }
  });
  const auto report = daemon.run();
  finished.store(true);
  watcher.join();
  domain.stop();
  domain_thread.join();
  (void)(*running_server)->Shutdown(std::chrono::system_clock::now() + RPC_SHUTDOWN_GRACE);
  if (exporter != nullptr) {
    exporter->stop();
  }
  if (!report) {
    return fail(report.error().message);
  }
  return DAEMON_DONE;
}

}  // namespace

auto main(int argc, char** argv) -> int {
  (void)argc;
  (void)argv;
  try {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);
    const auto lookup = cms::generate::environment_lookup();
    const auto model_config = cms::generate::read_model_config(lookup);
    if (!model_config) {
      std::fprintf(stderr, "cms-generate-daemon: %s\n", model_config.error().message.c_str());
      return CONFIG_REFUSED;
    }
    const auto daemon_config = cms::generate::read_daemon_config(lookup);
    if (!daemon_config) {
      std::fprintf(stderr, "cms-generate-daemon: %s\n", daemon_config.error().message.c_str());
      return CONFIG_REFUSED;
    }
    return run(*model_config, *daemon_config, worker_identity());
  } catch (const std::exception& error) {
    return fail(error.what());
  }
}
