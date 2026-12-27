#include <cms/generate/transport.hpp>

#include <string>

#include "nats_transport.hpp"

namespace cms::generate {

auto make_generator_transport(const ModelConfig& config)
    -> Result<std::unique_ptr<GeneratorTransport>> {
  if (config.nats_url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMSLEARN_NATS_URL names no service endpoint"));
  }
  return make_jetstream_transport(config);
}

}  // namespace cms::generate
