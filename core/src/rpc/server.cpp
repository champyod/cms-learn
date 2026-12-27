#include <cms/rpc/server.hpp>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/health_check_service_interface.h>
#include <grpcpp/security/server_credentials.h>
#include <grpcpp/server_builder.h>

#include <cms/rpc/assertion.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/status.hpp>

namespace cms::rpc {
namespace {

auto init_reflection() noexcept -> bool {
  static std::once_flag once;
  std::call_once(once, []() { grpc::reflection::InitProtoReflectionServerBuilderPlugin(); });
  return true;
}

}  // namespace

RpcServer::RpcServer(RpcServerConfig config) : config_(std::move(config)) {
  IncomingAssertionPolicy policy;
  policy.expected_audience = config_.service_name;
  policy.expected_issuer =
      config_.assertion_issuer.empty() ? std::string(ASSERTION_ISSUER_DEFAULT) : config_.assertion_issuer;
  policy.allowed_peer_sans = config_.allowed_peer_sans;
  policy.extra_exempt_methods = config_.extra_exempt_methods;
  authenticator_ = std::make_shared<CallAuthenticator>(config_.key_source, std::move(policy));
}

void RpcServer::register_service(grpc::Service* service) {
  if (service != nullptr) {
    services_.push_back(service);
  }
}

auto RpcServer::start() -> Result<std::unique_ptr<grpc::Server>> {
  if (config_.service_name.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "RpcServerConfig.service_name is required"));
  }
  if (auto valid = validate_listen_address(config_.listen_addr); !valid) {
    return std::unexpected(valid.error());
  }
  if (config_.key_source == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "RpcServerConfig.key_source is required"));
  }
  MtlsConfig mtls = config_.mtls;
  if (mtls.identity.empty()) {
    mtls.identity = peer_san_for_service(config_.service_name);
  }
  auto credentials = make_server_credentials(mtls);
  if (!credentials) {
    return std::unexpected(credentials.error());
  }
  (*credentials)->SetAuthMetadataProcessor(
      std::make_shared<AssertionAuthMetadataProcessor>(authenticator_));
  auto sync = resolve_sync_server_options(config_.sync_options);
  if (!sync) {
    return std::unexpected(sync.error());
  }
  auto reflection = resolve_reflection_enabled(config_.enable_reflection);
  if (!reflection) {
    return std::unexpected(reflection.error());
  }
  if (config_.enable_health) {
    grpc::EnableDefaultHealthCheckService(true);
  }
  if (*reflection) {
    static_cast<void>(init_reflection());
  }
  grpc::ServerBuilder builder;
  builder.SetSyncServerOption(grpc::ServerBuilder::NUM_CQS, sync->num_cqs);
  builder.SetSyncServerOption(grpc::ServerBuilder::MIN_POLLERS, sync->min_pollers);
  builder.SetSyncServerOption(grpc::ServerBuilder::MAX_POLLERS, sync->max_pollers);
  int selected_port = 0;
  builder.AddListeningPort(config_.listen_addr, *credentials, &selected_port);
  for (auto* service : services_) {
    builder.RegisterService(service);
  }
  std::vector<std::unique_ptr<grpc::experimental::ServerInterceptorFactoryInterface>> factories;
  factories.push_back(std::make_unique<AssertionServerInterceptorFactory>(authenticator_));
  builder.experimental().SetInterceptorCreators(std::move(factories));
  auto server = builder.BuildAndStart();
  if (!server) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "gRPC server failed to bind listen address"));
  }
  if (selected_port == 0 && !config_.listen_addr.ends_with(":0")) {
    server->Shutdown();
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "gRPC server did not bind the requested address"));
  }
  bound_port_ = selected_port;
  resolved_sync_ = *sync;
  if (config_.enable_health) {
    set_service_health_status(*server, config_.service_name, true);
    set_service_health_status(*server, "cms.v1." + config_.service_name, true);
  }
  return server;
}

void set_service_health_status(grpc::Server& server, std::string_view service_name, bool serving) {
  auto* health = server.GetHealthCheckService();
  if (health == nullptr) {
    return;
  }
  health->SetServingStatus(serving);
  if (!service_name.empty()) {
    health->SetServingStatus(std::string(service_name), serving);
  }
}

}  // namespace cms::rpc
