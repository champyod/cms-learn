#pragma once

#include <memory>

#include <cms/error.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/generate/bank.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/control_client.hpp>
#include <cms/generate/daemon.hpp>

namespace cms::generate {

/// @brief Builds the Bank gRPC client the deployment configured.
///
/// @param config The worker's configuration, whose bank endpoint names the service.
/// @return The client, or the refusal naming the missing gRPC transport or endpoint.
[[nodiscard]] auto make_bank_client(const ModelConfig& config)
    -> Result<std::unique_ptr<BankClient>>;

/// @brief Builds the Control gRPC client the deployment configured.
[[nodiscard]] auto make_control_client(const ModelConfig& config)
    -> Result<std::unique_ptr<ControlClient>>;

/// @brief Builds the NATS JetStream transport the daemon reads jobs and cancels from.
/// @param worker The worker name written beside a Postgres lease claim.
/// @param shared_pool Optional shared pool; the transport owns one when null.
[[nodiscard]] auto make_generator_transport(const ModelConfig& config, std::string worker = {},
                                            const cms::db::PgPool* shared_pool = nullptr)
    -> Result<std::unique_ptr<GeneratorTransport>>;

}  // namespace cms::generate
