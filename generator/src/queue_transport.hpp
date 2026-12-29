#pragma once

#include <memory>
#include <string>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/daemon.hpp>

namespace cms::generate {

/// @brief Builds the Postgres FOR UPDATE SKIP LOCKED leased queue transport with LISTEN/NOTIFY.
[[nodiscard]] auto make_queue_transport(const ModelConfig& config, std::string worker,
                                        const cms::db::PgPool* shared_pool)
    -> Result<std::unique_ptr<GeneratorTransport>>;

}  // namespace cms::generate
