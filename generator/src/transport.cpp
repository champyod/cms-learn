#include <cms/generate/transport.hpp>

#include <string>
#include <string_view>

namespace cms::generate {
namespace {

constexpr std::string_view MISSING_TRANSPORT =
    "the gRPC client transport is not linked in this build; the service boundary is available only through "
    "the injected BankClient and ControlClient interfaces";

}  // namespace

auto make_bank_client(const ModelConfig& config) -> Result<std::unique_ptr<BankClient>> {
  if (config.bank_endpoint.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMSLEARN_BANK_ENDPOINT names no service endpoint"));
  }
  return std::unexpected(Error::make(ErrorCode::unavailable, std::string{MISSING_TRANSPORT}));
}

auto make_control_client(const ModelConfig& config) -> Result<std::unique_ptr<ControlClient>> {
  if (config.control_endpoint.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMSLEARN_CONTROL_ENDPOINT names no service endpoint"));
  }
  return std::unexpected(Error::make(ErrorCode::unavailable, std::string{MISSING_TRANSPORT}));
}

auto make_generator_transport(const ModelConfig& config)
    -> Result<std::unique_ptr<GeneratorTransport>> {
  if (config.nats_url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMSLEARN_NATS_URL names no service endpoint"));
  }
  return std::unexpected(Error::make(
      ErrorCode::unavailable,
      "the NATS JetStream client transport is not linked in this build; the daemon's frames and quota "
      "logic are available through the injected GeneratorTransport interface"));
}

}  // namespace cms::generate
