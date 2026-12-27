#pragma once

#include <memory>

#include <cms/error.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/daemon.hpp>

namespace cms::generate {

/// @brief Builds the JetStream transport from CMSLEARN_NATS_URL, or refuses the malformed URL.
[[nodiscard]] auto make_jetstream_transport(const ModelConfig& config)
    -> Result<std::unique_ptr<GeneratorTransport>>;

}  // namespace cms::generate
