#include <cms/rpc/client.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <grpcpp/channel.h>
#include <grpcpp/create_channel.h>
#include <grpcpp/support/channel_arguments.h>

#include <cms/rpc/assertion.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls.hpp>

namespace cms::rpc {
namespace {

auto valid_target(std::string_view target) noexcept -> bool {
  if (target.empty() || target.size() > 255 || target.front() == ':') {
    return false;
  }
  for (const char character : target) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7FU) {
      return false;
    }
  }
  return true;
}

}  // namespace

auto make_channel(const ChannelConfig& config) -> Result<std::shared_ptr<grpc::Channel>> {
  if (!valid_target(config.target)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "channel target must be a non-empty host:port"));
  }
  auto service = service_from_peer_san(config.expected_peer_san);
  if (!service) {
    return std::unexpected(config.expected_peer_san.empty()
                               ? Error::make(ErrorCode::invalid_argument,
                                             "expected_peer_san must be cms-<service>")
                               : Error::make(ErrorCode::invalid_argument,
                                             "expected_peer_san must be cms-<service>"));
  }
  std::string target_service = config.target_service.empty() ? *service : config.target_service;
  if (target_service != *service) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "target_service does not match expected_peer_san"));
  }
  auto credentials = make_channel_credentials(config.mtls);
  if (!credentials) {
    return std::unexpected(credentials.error());
  }
  grpc::ChannelArguments arguments;
  arguments.SetString(GRPC_SSL_TARGET_NAME_OVERRIDE_ARG, config.expected_peer_san);
  std::vector<std::unique_ptr<grpc::experimental::ClientInterceptorFactoryInterface>> factories;
  if (config.assertion_provider != nullptr) {
    OutgoingCallOptions default_call = config.default_call;
    if (default_call.target_service.empty()) {
      default_call.target_service = target_service;
    }
    if (default_call.target_service != target_service) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, "default_call target_service does not match channel target"));
    }
    factories.push_back(std::make_unique<AssertionClientInterceptorFactory>(
        config.assertion_provider, std::move(default_call)));
  }
  if (factories.empty()) {
    return grpc::CreateCustomChannel(config.target, *credentials, arguments);
  }
  return grpc::experimental::CreateCustomChannelWithInterceptors(config.target, *credentials,
                                                                 arguments, std::move(factories));
}

}  // namespace cms::rpc
