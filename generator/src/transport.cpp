#include <cms/generate/transport.hpp>

#include <string>

#include "queue_transport.hpp"

namespace cms::generate {

auto make_generator_transport(const ModelConfig& config, std::string worker,
                              const cms::db::PgPool* shared_pool)
    -> Result<std::unique_ptr<GeneratorTransport>> {
  if (config.database_url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "DATABASE_URL names no database for the generator queue"));
  }
  if (config.nats_url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_NATS_URL names no service endpoint"));
  }
  return make_queue_transport(config, std::move(worker), shared_pool);
}

}  // namespace cms::generate
