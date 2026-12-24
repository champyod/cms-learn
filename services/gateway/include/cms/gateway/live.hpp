#pragma once

#include <memory>
#include <string>

#include <cms/error.hpp>
#include <cms/gateway/backend.hpp>
#include <cms/gateway/judge_bridge.hpp>

namespace cms::gateway {

/// @brief East-West endpoints and mTLS material for the live gRPC backend.
struct LiveConfig {
  std::string auth_endpoint;
  std::string bank_endpoint;
  std::string classroom_endpoint;
  std::string submission_endpoint;
  std::string control_endpoint;
  std::string public_origin;
  std::string mtls_cert_file;
  std::string mtls_key_file;
  std::string mtls_ca_file;
  std::string identity{"cms-gateway"};
  std::string assertion_issuer{"cms-auth"};
};

/// @brief Live transport backend implementing every gateway client over mTLS and PASETO.
class LiveBackend {
 public:
  virtual ~LiveBackend() = default;

  /// @brief Returns the client interfaces backed by live channels.
  [[nodiscard]] virtual GatewayServices services() = 0;

  /// @brief Returns the judge event source backing SSE streams.
  [[nodiscard]] virtual std::shared_ptr<JudgeEventSource> judge_source() = 0;
};

/// @brief Builds the live backend or fails with the first configuration or channel error.
[[nodiscard]] Result<std::unique_ptr<LiveBackend>> make_live_backend(const LiveConfig& config);

}  // namespace cms::gateway
