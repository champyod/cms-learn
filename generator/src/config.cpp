#include <cms/generate/config.hpp>
#include <cms/generate/seal_key.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/rpc/config.hpp>

namespace cms::generate {
namespace {

struct RequiredKey {
  std::string_view variable;
  std::string ModelConfig::*member;
};

constexpr auto REQUIRED_KEYS = std::array{
    RequiredKey{"CMS_S3_ENDPOINT", &ModelConfig::store_endpoint},
    RequiredKey{"CMS_S3_REGION", &ModelConfig::store_region},
    RequiredKey{"CMS_S3_BUCKET", &ModelConfig::store_bucket},
    RequiredKey{"AWS_ACCESS_KEY_ID", &ModelConfig::store_access_key_id},
    RequiredKey{"AWS_SECRET_ACCESS_KEY", &ModelConfig::store_secret_access_key},
    RequiredKey{"CMS_CONTENT_ROOT", &ModelConfig::content_root},
    RequiredKey{"CMS_GENERATOR_COMMIT", &ModelConfig::commit_id},
    RequiredKey{"CMS_NATS_URL", &ModelConfig::nats_url},
};

struct OptionalKey {
  std::string_view variable;
  std::string ModelConfig::*member;
};

constexpr auto OPTIONAL_KEYS = std::array{
    OptionalKey{"CMS_GENERATOR_PROVER_COMMAND", &ModelConfig::prover_command},
    OptionalKey{"CMS_GENERATOR_PROOF_MODEL", &ModelConfig::proof_model},
    OptionalKey{"CMS_S3_CA_FILE", &ModelConfig::store_ca_file},
    OptionalKey{"CMS_NATS_CA_FILE", &ModelConfig::nats_ca_file},
};

constexpr std::string_view SEAL_KEY_FILE_VARIABLE = "CMS_GENERATOR_SEAL_KEY_FILE";

}  // namespace

auto environment_lookup() -> std::function<std::string(std::string_view)> {
  return [](std::string_view name) {
    const auto* value = std::getenv(std::string{name}.c_str());
    return value == nullptr ? std::string{} : std::string{value};
  };
}

auto parse_execution_mode(std::string_view value) -> Result<ExecutionMode> {
  if (value.empty() || value == "delegate") {
    return ExecutionMode::delegate;
  }
  if (value == "local") {
    return ExecutionMode::local;
  }
  return std::unexpected(Error::make(
      ErrorCode::invalid_argument,
      std::string{EXECUTION_MODE_VARIABLE} + " holds \"" + std::string{value} +
          "\": accepted values are delegate (default) or local (explicit dev mode)"));
}

auto execution_mode_name(ExecutionMode mode) -> std::string_view {
  return mode == ExecutionMode::delegate ? "delegate" : "local";
}

auto read_llm_budget_cap(const std::function<std::string(std::string_view)>& lookup)
    -> Result<std::uint64_t> {
  auto text = lookup(LLM_BUDGET_VARIABLE);
  if (text.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string{LLM_BUDGET_VARIABLE} + " is missing: set a positive per-organization LLM call cap"));
  }
  auto value = std::uint64_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value == 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string{LLM_BUDGET_VARIABLE} + " holds \"" + text +
            "\": the per-organization LLM call cap must be a positive whole number, never zero"));
  }
  return value;
}

auto read_db_max_connections(const std::function<std::string(std::string_view)>& lookup)
    -> Result<std::size_t> {
  const auto text = lookup(DB_MAX_CONNECTIONS_VARIABLE);
  if (text.empty()) {
    return DEFAULT_DB_MAX_CONNECTIONS;
  }
  const auto numeric = std::all_of(text.begin(), text.end(), [](unsigned char character) {
    return character >= '0' && character <= '9';
  });
  auto value = std::size_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (!numeric || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
      value < MIN_DB_MAX_CONNECTIONS || value > MAX_DB_MAX_CONNECTIONS) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        std::string{DB_MAX_CONNECTIONS_VARIABLE} + " holds \"" + text +
            "\": the generator database pool size must be a whole number from " +
            std::to_string(MIN_DB_MAX_CONNECTIONS) + " to " +
            std::to_string(MAX_DB_MAX_CONNECTIONS)));
  }
  return value;
}

auto read_model_config(const std::function<std::string(std::string_view)>& lookup)
    -> Result<ModelConfig> {
  auto config = ModelConfig{};
  auto named = std::string{};
  const auto add_missing = [&named](std::string_view key) {
    if (!named.empty()) {
      named += ", ";
    }
    named += key;
  };
  const auto env = [&lookup](std::string_view name) -> std::optional<std::string> {
    auto value = lookup(name);
    if (value.empty()) {
      return std::nullopt;
    }
    return value;
  };
  const auto runtime = cms::rpc::load_runtime_config_from_env(
      env, cms::rpc::RuntimeConfigLoadOptions{.require_database_url = true});
  for (const auto& key : REQUIRED_KEYS) {
    const auto value = lookup(key.variable);
    if (value.empty()) {
      add_missing(key.variable);
      continue;
    }
    config.*(key.member) = value;
  }
  const auto seal_file = lookup(SEAL_KEY_FILE_VARIABLE);
  if (seal_file.empty()) {
    add_missing(SEAL_KEY_FILE_VARIABLE);
  }
  if (!runtime) {
    if (!named.empty()) {
      named += "; ";
    }
    named += runtime.error().message;
  }
  if (!named.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the generator worker is missing or has invalid configuration: " +
                                           named));
  }
  config.runtime = *runtime;
  config.database_url = config.runtime.database_url;
  config.bank_endpoint = config.runtime.bank_endpoint;
  config.control_endpoint = config.runtime.control_endpoint;
  config.auth_endpoint = config.runtime.auth_endpoint;
  config.mtls_cert_file = config.runtime.mtls_cert_file;
  config.mtls_key_file = config.runtime.mtls_key_file;
  config.mtls_ca_file = config.runtime.mtls_ca_file;
  config.mtls_identity = config.runtime.mtls_identity;
  auto decoded = read_seal_key_file(seal_file, SEAL_KEY_FILE_VARIABLE);
  if (!decoded) {
    return std::unexpected(decoded.error());
  }
  config.seal_key = std::move(*decoded);
  for (const auto& key : OPTIONAL_KEYS) {
    config.*(key.member) = lookup(key.variable);
  }
  const auto budget = read_llm_budget_cap(lookup);
  if (!budget) {
    return std::unexpected(budget.error());
  }
  config.llm_budget_per_org = *budget;
  const auto mode = parse_execution_mode(lookup(EXECUTION_MODE_VARIABLE));
  if (!mode) {
    return std::unexpected(mode.error());
  }
  config.execution_mode = *mode;
  return config;
}

}  // namespace cms::generate
