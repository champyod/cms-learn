#pragma once

#include <memory>
#include <string>

#include <grpcpp/grpcpp.h>

#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/mtls_metadata.hpp>

namespace cms::rpc {

/// @brief One outbound mTLS channel to a named service.
struct ChannelConfig {
  std::string target;
  MtlsConfig mtls;
  std::string expected_peer_san;
  std::string target_service;
  std::shared_ptr<AssertionProvider> assertion_provider;
  OutgoingCallOptions default_call;
};

/// @brief Creates an mTLS channel that verifies the server SAN and optionally stamps assertions.
[[nodiscard]] auto make_channel(const ChannelConfig& config)
    -> Result<std::shared_ptr<grpc::Channel>>;

}  // namespace cms::rpc
