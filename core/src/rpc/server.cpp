#include <cms/rpc/server.hpp>

#include <chrono>
#include <cstdint>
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
#include <cms/rpc/mtls_metadata.hpp>
#include <cms/rpc/status.hpp>
#include <cms/obs/observability.hpp>

namespace cms::rpc {
namespace {

auto init_reflection() noexcept -> bool {
  static std::once_flag once;
  std::call_once(once, []() { grpc::reflection::InitProtoReflectionServerBuilderPlugin(); });
  return true;
}

auto now_unix_nanos() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto traceparent_from(const grpc::ServerContextBase& context) -> std::string {
  for (const auto& [raw_key, raw_value] : context.client_metadata()) {
    const std::string_view key{raw_key.data(), raw_key.size()};
    if (key == METADATA_TRACEPARENT) {
      return std::string{raw_value.data(), raw_value.size()};
    }
  }
  return {};
}

class TelemetryServerInterceptor final : public grpc::experimental::Interceptor {
 public:
  TelemetryServerInterceptor(std::shared_ptr<obs::OtlpHttpExporter> exporter,
                             grpc::experimental::ServerRpcInfo* info)
      : exporter_(std::move(exporter)),
        method_(info == nullptr || info->method() == nullptr ? std::string{}
                                                             : std::string{info->method()}),
        context_(info == nullptr ? nullptr : info->server_context()) {}

  void Intercept(grpc::experimental::InterceptorBatchMethods* methods) override {
    if (!started_) {
      started_ = true;
      start_steady_ = std::chrono::steady_clock::now();
      start_unix_ns_ = now_unix_nanos();
      identify_trace();
    }
    const bool finalizing = methods->QueryInterceptionHookPoint(
        grpc::experimental::InterceptionHookPoints::PRE_SEND_STATUS);
    const bool cancelling = methods->QueryInterceptionHookPoint(
        grpc::experimental::InterceptionHookPoints::PRE_SEND_CANCEL);
    const bool finishing = !finished_ && (finalizing || cancelling);
    if (finishing) {
      finished_ = true;
    }
    auto exporter = exporter_;
    const std::string method = method_;
    const std::string trace_id = trace_id_;
    const std::string span_id = span_id_;
    const std::string parent_span_id = parent_span_id_;
    const auto start_steady = start_steady_;
    const auto start_unix_ns = start_unix_ns_;
    methods->Proceed();
    if (!finishing) {
      return;
    }
    const bool ok = finalizing ? methods->GetSendStatus().ok() : false;
    if (exporter == nullptr) {
      return;
    }
    static_cast<void>(exporter->record_span(obs::SpanRecord{
        .name = method,
        .trace_id = trace_id,
        .span_id = span_id,
        .parent_span_id = parent_span_id,
        .start_unix_ns = start_unix_ns,
        .end_unix_ns = now_unix_nanos(),
        .ok = ok,
    }));
    const double duration_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_steady)
            .count();
    exporter->record_request(method, duration_ms, !ok);
  }

 private:
  void identify_trace() {
    auto generated = obs::generate_trace_context(true);
    if (generated) {
      trace_id_ = generated->trace_id;
      span_id_ = generated->span_id;
    }
    if (context_ == nullptr) {
      return;
    }
    const auto traceparent = traceparent_from(*context_);
    if (traceparent.empty()) {
      return;
    }
    auto parsed = obs::parse_traceparent(traceparent);
    if (parsed) {
      trace_id_ = parsed->trace_id;
      parent_span_id_ = parsed->span_id;
    }
  }

  std::shared_ptr<obs::OtlpHttpExporter> exporter_;
  std::string method_;
  grpc::ServerContextBase* context_;
  bool started_{false};
  bool finished_{false};
  std::chrono::steady_clock::time_point start_steady_{};
  std::int64_t start_unix_ns_{0};
  std::string trace_id_;
  std::string span_id_;
  std::string parent_span_id_;
};

class TelemetryServerInterceptorFactory final
    : public grpc::experimental::ServerInterceptorFactoryInterface {
 public:
  explicit TelemetryServerInterceptorFactory(std::shared_ptr<obs::OtlpHttpExporter> exporter)
      : exporter_(std::move(exporter)) {}

  grpc::experimental::Interceptor* CreateServerInterceptor(
      grpc::experimental::ServerRpcInfo* info) override {
    if (exporter_ == nullptr || info == nullptr) {
      return nullptr;
    }
    return new TelemetryServerInterceptor(exporter_, info);
  }

 private:
  std::shared_ptr<obs::OtlpHttpExporter> exporter_;
};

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
  if (config_.exporter != nullptr) {
    factories.push_back(std::make_unique<TelemetryServerInterceptorFactory>(config_.exporter));
  }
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
