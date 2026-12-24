#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/mtls_metadata.hpp>

namespace cms::rpc {

/// @brief Configuration for one East-West gRPC service listener.
struct RpcServerConfig {
  std::string listen_addr;
  std::string service_name;
  MtlsConfig mtls;
  std::string assertion_issuer{ASSERTION_ISSUER_DEFAULT};
  std::vector<std::string> allowed_peer_sans{std::string(CALLER_GATEWAY_SAN),
                                             std::string(CALLER_CONTROL_SAN),
                                             std::string(CALLER_GENERATOR_SAN),
                                             std::string(CALLER_SUBMISSION_SAN),
                                             std::string(CALLER_CLASSROOM_SAN)};
  std::shared_ptr<AssertionKeySource> key_source;
  bool enable_health{true};
  // Off unless requested here or through CMS_RPC_ENABLE_REFLECTION (1/0/true/false).
  bool enable_reflection{false};
  // Sync server worker pool sizing; zero fields read CMS_RPC_* or safe defaults (2/2/8).
  SyncServerOptions sync_options;
  std::vector<std::string> extra_exempt_methods;
};

/// @brief Builds and starts one mTLS gRPC server with assertion verification, health and reflection.
class RpcServer {
 public:
  explicit RpcServer(RpcServerConfig config);

  /// @brief Registers a service implementation; the caller keeps it alive while the server runs.
  void register_service(grpc::Service* service);

  /// @brief Starts listening; fails loudly on invalid address, missing TLS files or bind failure.
  [[nodiscard]] auto start() -> Result<std::unique_ptr<grpc::Server>>;

  /// @brief Authenticator shared by the interceptor and handler-side checks.
  [[nodiscard]] auto authenticator() const noexcept -> std::shared_ptr<CallAuthenticator> {
    return authenticator_;
  }

  [[nodiscard]] auto config() const noexcept -> const RpcServerConfig& { return config_; }

  /// @brief Port actually bound by the last start(); useful when listen_addr used port 0.
  [[nodiscard]] auto bound_port() const noexcept -> int { return bound_port_; }

  /// @brief Sync server worker sizing applied by the last start().
  [[nodiscard]] auto resolved_sync_options() const noexcept -> const SyncServerOptions& {
    return resolved_sync_;
  }

 private:
  RpcServerConfig config_;
  std::shared_ptr<CallAuthenticator> authenticator_;
  std::vector<grpc::Service*> services_;
  int bound_port_{0};
  SyncServerOptions resolved_sync_;
};

/// @brief Sets overall and per-service health status on a started server.
void set_service_health_status(grpc::Server& server, std::string_view service_name, bool serving);

}  // namespace cms::rpc
