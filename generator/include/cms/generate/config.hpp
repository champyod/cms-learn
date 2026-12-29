#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::generate {

inline constexpr std::string_view LLM_BUDGET_VARIABLE = "CMS_GENERATOR_MAX_LLM_CALLS_PER_ORG";
inline constexpr std::string_view EXECUTION_MODE_VARIABLE = "CMS_GENERATOR_EXECUTION_MODE";

/// @brief Where untrusted compilation and execution of model-written programs runs (ADR 0086).
enum class ExecutionMode : std::uint8_t { delegate, local };

/// @brief Reads CMS_GENERATOR_EXECUTION_MODE: `delegate` (default) or `local` (explicit dev mode).
[[nodiscard]] auto parse_execution_mode(std::string_view value) -> Result<ExecutionMode>;

/// @brief The configuration spelling of @p mode.
[[nodiscard]] auto execution_mode_name(ExecutionMode mode) -> std::string_view;

/// The bounded pool of PostgreSQL connections the daemon keeps for its job state. The deployment
/// role caps the same service at eight connections, so eight is the default and 64 the ceiling.
inline constexpr std::string_view DB_MAX_CONNECTIONS_VARIABLE = "CMS_GENERATOR_DB_MAX_CONNECTIONS";
inline constexpr std::size_t DEFAULT_DB_MAX_CONNECTIONS = 8;
inline constexpr std::size_t MIN_DB_MAX_CONNECTIONS = 1;
inline constexpr std::size_t MAX_DB_MAX_CONNECTIONS = 64;

/// @brief The deployer's configuration (ADR 0028): the database the record is written to; the certifier's own connection;
/// the object store every artefact's bytes go to; the content root the vocabulary is read from; the commit the
/// evidence is produced from, which the certificate records; and the deployment's key, which is what opens a model's
/// sealed key.
///
/// The model itself is not here: its endpoint, model id, protocol and key are the operator's record in the database
/// (ADR 0055), so nothing in the environment can override or be required alongside it. A model record's key is stored
/// sealed (ADR 0054 §4), so the sealer has to hold the deployment's key before the record can be used at all — without
/// it every job would fail at its first step while the record looked correct. No member has a default, because a
/// default chosen in our environment is a product that works where we work.
struct ModelConfig {
  /// The shared East-West runtime configuration read through cms::rpc::RuntimeConfig.
  cms::rpc::RuntimeConfig runtime;
  std::string database_url;
  std::string store_endpoint;
  std::string store_region;
  std::string store_bucket;
  std::string store_access_key_id;
  std::string store_secret_access_key;
  /// The CA bundle the HTTPS object store endpoint verifies against (CMS_S3_CA_FILE).
  std::string store_ca_file;
  std::string content_root;
  std::string commit_id;
  std::string seal_key;
  /// The command that checks a proof file, or nothing when this deployment has no prover. It runs in this process's
  /// own environment, the way the compiler that builds a program does, because a proof file is model-written text
  /// and is already handled as untrusted input.
  std::string prover_command;
  /// The model a proof is asked of, when it differs from the model the other stages use. Empty means one model for
  /// every stage, which is what a deployment with a single capable record wants.
  std::string proof_model;
  /// The Bank service endpoint the worker reaches task facts and RecordCertification through.
  std::string bank_endpoint;
  /// The Control service endpoint the worker reaches the active snapshot and model record through.
  std::string control_endpoint;
  /// The NATS endpoint the worker and its daemon speak to judge probes on.
  std::string nats_url;
  /// The Auth service endpoint the client channels mint their East-West assertions from.
  std::string auth_endpoint;
  /// The mTLS files the client channels present and verify the service peers with.
  std::string mtls_cert_file;
  std::string mtls_key_file;
  std::string mtls_ca_file;
  /// The CA bundle the TLS NATS connection verifies against; empty uses mtls_ca_file.
  std::string nats_ca_file;
  /// The certificate identity the generator presents on an East-West channel.
  std::string mtls_identity;
  /// The per-organization monthly LLM call budget; must be positive (zero is never unlimited).
  std::uint64_t llm_budget_per_org{0};
  /// Untrusted code execution placement; delegate is the production default (ADR 0086).
  ExecutionMode execution_mode{ExecutionMode::delegate};
};

/// @brief Reads the required positive per-organization LLM call cap, naming the key on any other value.
[[nodiscard]] auto read_llm_budget_cap(const std::function<std::string(std::string_view)>& lookup)
    -> Result<std::uint64_t>;

/// @brief Reads the daemon's bounded database pool size; unset or empty keeps the default of eight.
/// @return A value in [1, 64], or a refusal naming the key and the accepted range.
[[nodiscard]] auto read_db_max_connections(const std::function<std::string(std::string_view)>& lookup)
    -> Result<std::size_t>;

/// @brief Reads the worker's configuration from the environment.
///
/// @param lookup Reads one variable; injected so a test can supply a table instead of a process environment.
/// @return The configuration, or an error naming every missing key — never its value, because the key is here.
[[nodiscard]] auto read_model_config(const std::function<std::string(std::string_view)>& lookup)
    -> Result<ModelConfig>;

/// @brief The process environment as the lookup above expects it.
[[nodiscard]] auto environment_lookup() -> std::function<std::string(std::string_view)>;

}  // namespace cms::generate
