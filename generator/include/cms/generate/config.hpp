#pragma once

#include <functional>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::generate {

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
  std::string database_url;
  /// The certifier's own role: the grants that decide a verification are its, not the generator's (ADR 0046).
  std::string certifier_database_url;
  std::string store_endpoint;
  std::string store_region;
  std::string store_bucket;
  std::string store_access_key_id;
  std::string store_secret_access_key;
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
};

/// @brief Reads the worker's configuration from the environment.
///
/// @param lookup Reads one variable; injected so a test can supply a table instead of a process environment.
/// @return The configuration, or an error naming every missing key — never its value, because the key is here.
[[nodiscard]] auto read_model_config(const std::function<std::string(std::string_view)>& lookup)
    -> Result<ModelConfig>;

/// @brief The process environment as the lookup above expects it.
[[nodiscard]] auto environment_lookup() -> std::function<std::string(std::string_view)>;

}  // namespace cms::generate
