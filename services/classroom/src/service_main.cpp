#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include <sodium.h>

#include <cms/db/pg_pool.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/classroom/event_mesh.hpp>
#include <cms/obs/observability.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>

#include "classroom_service.hpp"
#include "submission_gateway.hpp"

namespace {

constexpr std::size_t CLASSROOM_POOL_MAX_CONNECTIONS = 15;
constexpr std::int32_t MTLS_REFRESH_SECONDS = 600;
constexpr const char* SUBMISSION_TIMEOUT_ENV = "CMS_CLASSROOM_SUBMISSION_TIMEOUT_MS";
constexpr std::int64_t DEFAULT_SUBMISSION_TIMEOUT_MS = 5000;
constexpr std::int64_t MAX_SUBMISSION_TIMEOUT_MS = 60000;
constexpr const char* SIMILARITY_DEADLINE_ENV = "CMS_CLASSROOM_SIMILARITY_DEADLINE_MS";
constexpr std::int64_t DEFAULT_SIMILARITY_DEADLINE_MS = 60000;
constexpr std::int64_t MAX_SIMILARITY_DEADLINE_MS = 600000;
constexpr std::int32_t SHUTDOWN_GRACE_SECONDS = 5;
constexpr int RELAY_INTERVAL_MS = 250;
constexpr std::int32_t RELAY_BATCH_SIZE = 64;

std::atomic<bool> g_stop_requested{false};

void handle_termination_signal(int /*signum*/) { g_stop_requested.store(true); }

auto load_milliseconds_env(const char* name, std::int64_t default_ms, std::int64_t max_ms)
    -> cms::Result<std::chrono::milliseconds> {
  const char* raw = std::getenv(name);
  if (raw == nullptr) {
    return std::chrono::milliseconds{default_ms};
  }
  std::int64_t value = 0;
  const std::string_view text{raw};
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || ec != std::errc{} || ptr != text.data() + text.size() || value <= 0 ||
      value > max_ms) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument, std::string{name} + " must be an integer in 1.." +
                                                std::to_string(max_ms)));
  }
  return std::chrono::milliseconds{value};
}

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
    std::fprintf(stderr, "cms_classroom: libsodium initialization failed\n");
    return 1;
  }
  auto runtime = cms::rpc::load_runtime_config(
      cms::rpc::RuntimeConfigLoadOptions{.require_database_url = true});
  if (!runtime.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", runtime.error().message.c_str());
    return 1;
  }
  auto submission_rpc_deadline = load_milliseconds_env(
      SUBMISSION_TIMEOUT_ENV, DEFAULT_SUBMISSION_TIMEOUT_MS, MAX_SUBMISSION_TIMEOUT_MS);
  if (!submission_rpc_deadline.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", submission_rpc_deadline.error().message.c_str());
    return 1;
  }
  auto similarity_deadline = load_milliseconds_env(
      SIMILARITY_DEADLINE_ENV, DEFAULT_SIMILARITY_DEADLINE_MS, MAX_SIMILARITY_DEADLINE_MS);
  if (!similarity_deadline.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", similarity_deadline.error().message.c_str());
    return 1;
  }
  auto pool_config = cms::rpc::make_pg_pool_config(runtime->database_url,
                                                   CLASSROOM_POOL_MAX_CONNECTIONS,
                                                   "cms-classroom");
  if (!pool_config.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", pool_config.error().message.c_str());
    return 1;
  }
  auto pool = cms::db::PgPool::create(*pool_config);
  if (!pool.has_value()) {
    std::fprintf(stderr, "cms_classroom: database pool failed: %s\n",
                 pool.error().message.c_str());
    return 1;
  }
  auto auth_endpoint = cms::rpc::service_endpoint(*runtime, "auth");
  if (!auth_endpoint.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", auth_endpoint.error().message.c_str());
    return 1;
  }
  auto submission_endpoint = cms::rpc::service_endpoint(*runtime, "submission");
  if (!submission_endpoint.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", submission_endpoint.error().message.c_str());
    return 1;
  }
  auto auth_target = cms::rpc::endpoint_to_target(*auth_endpoint);
  if (!auth_target.has_value()) {
    std::fprintf(stderr, "cms_classroom: CMS_AUTH_ENDPOINT: %s\n",
                 auth_target.error().message.c_str());
    return 1;
  }
  auto submission_target = cms::rpc::endpoint_to_target(*submission_endpoint);
  if (!submission_target.has_value()) {
    std::fprintf(stderr, "cms_classroom: CMS_SUBMISSION_ENDPOINT: %s\n",
                 submission_target.error().message.c_str());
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
    std::fprintf(stderr, "cms_classroom: auth JWKS channel failed: %s\n",
                 auth_channel.error().message.c_str());
    return 1;
  }
  auto key_source = std::make_shared<cms::rpc::JwksKeySource>(
      cms::rpc::JwksKeySource::Options{.auth_channel = *auth_channel});

  auto submission_channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = *submission_target,
      .mtls = mtls,
      .expected_peer_san = cms::rpc::peer_san_for_service("submission"),
      .target_service = "submission",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  if (!submission_channel.has_value()) {
    std::fprintf(stderr, "cms_classroom: submission channel failed: %s\n",
                 submission_channel.error().message.c_str());
    return 1;
  }
  auto assertion_provider = std::make_shared<cms::rpc::AuthAssertionProvider>(
      cms::rpc::AuthAssertionProvider::Options{.auth_channel = *auth_channel,
                                               .ttl_seconds = 60});
  cms::rpc::OutgoingCallOptions submission_call;
  submission_call.target_service = "submission";
  submission_call.subject.sub = "classroom";
  submission_call.subject.actor_kind = "service";
  submission_call.subject.caps = {"submission:read"};
  auto submission_gateway = std::make_shared<cms::classroom::GrpcSubmissionGateway>(
      *submission_channel, assertion_provider, submission_call, *submission_rpc_deadline);

  auto nats_config = cms::classroom::load_classroom_nats_config_from_env();
  if (!nats_config.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", nats_config.error().message.c_str());
    return 1;
  }
  auto nats_client = std::make_shared<cms::bus::NatsJetStreamClient>(*nats_config);
  cms::classroom::ClassroomGrpcService service{*pool, submission_gateway, *similarity_deadline};

  auto started_exporter = cms::obs::start_otlp_http_exporter_from_env("classroom");
  if (!started_exporter.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", started_exporter.error().message.c_str());
    return 1;
  }
  const auto& exporter = *started_exporter;

  cms::rpc::RpcServerConfig server_config;
  server_config.listen_addr = runtime->listen_addr;
  server_config.service_name = "classroom";
  server_config.mtls = mtls;
  server_config.assertion_issuer = runtime->assertion_issuer;
  server_config.allowed_peer_sans = {std::string(cms::rpc::CALLER_GATEWAY_SAN)};
  server_config.key_source = key_source;
  server_config.enable_health = true;
  server_config.exporter = exporter;
  cms::rpc::RpcServer rpc_server{server_config};
  rpc_server.register_service(&service);
  auto running_server = rpc_server.start();
  if (!running_server.has_value()) {
    std::fprintf(stderr, "cms_classroom: %s\n", running_server.error().message.c_str());
    return 1;
  }

  std::signal(SIGINT, handle_termination_signal);
  std::signal(SIGTERM, handle_termination_signal);
  std::signal(SIGPIPE, SIG_IGN);
  auto live_config = cms::classroom::ClassroomLiveConfig{};
  auto domain_consumer = cms::bus::DomainEventConsumer{
      *nats_client, *nats_client, cms::classroom::classroom_domain_consumer_options(),
      [&pool](const cms::bus::NatsMessage& message) {
        return cms::classroom::handle_classroom_domain_event(**pool, message);
      }};
  auto control_consumer = cms::bus::DomainEventConsumer{
      *nats_client, *nats_client,
      cms::classroom::classroom_control_consumer_options(
          cms::classroom::classroom_instance_name()),
      [&live_config](const cms::bus::NatsMessage& message) {
        return cms::classroom::handle_classroom_control_event(live_config, message);
      }};
  auto domain_thread = std::thread([&domain_consumer]() {
    static_cast<void>(domain_consumer.run());
  });
  auto control_thread = std::thread([&control_consumer]() {
    static_cast<void>(control_consumer.run());
  });
  auto relay_thread = std::thread([&pool, &nats_client]() {
    while (!g_stop_requested.load()) {
      const auto report = cms::classroom::classroom_relay_outbox_once(
          **pool, *nats_client, RELAY_BATCH_SIZE);
      if (!report.has_value()) {
        std::fprintf(stderr, "cms_classroom: outbox relay failed: %s\n",
                     report.error().message.c_str());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(RELAY_INTERVAL_MS));
    }
  });
  std::printf("cms_classroom: serving gRPC on %s (port %d)\n", runtime->listen_addr.c_str(),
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
