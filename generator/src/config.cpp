#include <cms/generate/config.hpp>
#include <cms/generate/seal_key.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <cms/rpc/config.hpp>

namespace cms::generate {
namespace {

struct RequiredKey {
  std::string_view variable;
  std::string_view legacy;
  std::string ModelConfig::*member;
};

constexpr auto REQUIRED_KEYS = std::array{
    RequiredKey{"DATABASE_URL", "CMSLEARN_DATABASE_URL", &ModelConfig::database_url},
    RequiredKey{"CMS_S3_ENDPOINT", "CMSLEARN_S3_ENDPOINT", &ModelConfig::store_endpoint},
    RequiredKey{"CMS_S3_REGION", "CMSLEARN_S3_REGION", &ModelConfig::store_region},
    RequiredKey{"CMS_S3_BUCKET", "CMSLEARN_S3_BUCKET", &ModelConfig::store_bucket},
    RequiredKey{"AWS_ACCESS_KEY_ID", "CMSLEARN_S3_ACCESS_KEY_ID", &ModelConfig::store_access_key_id},
    RequiredKey{"AWS_SECRET_ACCESS_KEY", "CMSLEARN_S3_SECRET_ACCESS_KEY", &ModelConfig::store_secret_access_key},
    RequiredKey{"CMS_CONTENT_ROOT", "CMSLEARN_CONTENT_ROOT", &ModelConfig::content_root},
    RequiredKey{"CMS_GENERATOR_COMMIT", "CMSLEARN_COMMIT", &ModelConfig::commit_id},
};

struct OptionalKey {
  std::string_view variable;
  std::string_view legacy;
  std::string ModelConfig::*member;
};

constexpr auto OPTIONAL_KEYS = std::array{
    OptionalKey{"CMS_GENERATOR_PROVER_COMMAND", "CMSLEARN_PROVER_COMMAND", &ModelConfig::prover_command},
    OptionalKey{"CMS_GENERATOR_PROOF_MODEL", "CMSLEARN_PROOF_MODEL", &ModelConfig::proof_model},
    OptionalKey{"CMS_BANK_ENDPOINT", "CMSLEARN_BANK_ENDPOINT", &ModelConfig::bank_endpoint},
    OptionalKey{"CMS_CONTROL_ENDPOINT", "CMSLEARN_CONTROL_ENDPOINT", &ModelConfig::control_endpoint},
    OptionalKey{"CMS_NATS_URL", "CMSLEARN_NATS_URL", &ModelConfig::nats_url},
    OptionalKey{"CMS_S3_CA_FILE", "", &ModelConfig::store_ca_file},
    OptionalKey{"CMS_NATS_CA_FILE", "", &ModelConfig::nats_ca_file},
};

constexpr std::string_view SEAL_KEY_FILE_VARIABLE = "CMS_GENERATOR_SEAL_KEY_FILE";
constexpr std::string_view LEGACY_SEAL_KEY_VARIABLE = "CMSLEARN_SEAL_KEY";

auto pick(const std::function<std::string(std::string_view)>& lookup, std::string_view variable,
          std::string_view legacy) -> std::string {
  auto value = lookup(variable);
  if (value.empty() && !legacy.empty()) {
    value = lookup(legacy);
  }
  return value;
}

auto optional_or(const std::function<std::string(std::string_view)>& lookup, std::string_view name,
                 std::string_view fallback) -> std::string {
  const auto value = lookup(name);
  return value.empty() ? std::string{fallback} : value;
}

}  // namespace

auto environment_lookup() -> std::function<std::string(std::string_view)> {
  return [](std::string_view name) {
    const auto* value = std::getenv(std::string{name}.c_str());
    return value == nullptr ? std::string{} : std::string{value};
  };
}

auto read_llm_budget_cap(const std::function<std::string(std::string_view)>& lookup)
    -> Result<std::uint64_t> {
  auto text = lookup(LLM_BUDGET_VARIABLE);
  if (text.empty()) {
    text = lookup("CMSLEARN_GENERATOR_MAX_LLM_CALLS_PER_ORG");
  }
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
  auto missing = std::vector<std::string>{};
  for (const auto& key : REQUIRED_KEYS) {
    const auto value = pick(lookup, key.variable, key.legacy);
    if (value.empty()) {
      missing.emplace_back(key.variable);
      continue;
    }
    config.*(key.member) = value;
  }
  const auto seal_file = lookup(SEAL_KEY_FILE_VARIABLE);
  const auto legacy_seal = lookup(LEGACY_SEAL_KEY_VARIABLE);
  if (seal_file.empty() && legacy_seal.empty()) {
    missing.emplace_back(SEAL_KEY_FILE_VARIABLE);
  }
  if (!missing.empty()) {
    auto named = std::string{};
    for (const auto& key : missing) {
      if (!named.empty()) {
        named += ", ";
      }
      named += key;
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the generator worker is missing its configuration: " + named));
  }
  if (!seal_file.empty()) {
    auto decoded = read_seal_key_file(seal_file, SEAL_KEY_FILE_VARIABLE);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    config.seal_key = std::move(*decoded);
  } else {
    auto decoded = decode_seal_key_material(legacy_seal, LEGACY_SEAL_KEY_VARIABLE);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    config.seal_key = std::move(*decoded);
  }
  for (const auto& key : OPTIONAL_KEYS) {
    config.*(key.member) = pick(lookup, key.variable, key.legacy);
  }
  config.auth_endpoint = lookup("CMS_AUTH_ENDPOINT");
  config.mtls_cert_file = optional_or(lookup, "CMS_MTLS_CERT_FILE", cms::rpc::DEFAULT_TLS_CERT_FILE);
  config.mtls_key_file = optional_or(lookup, "CMS_MTLS_KEY_FILE", cms::rpc::DEFAULT_TLS_KEY_FILE);
  config.mtls_ca_file = optional_or(lookup, "CMS_MTLS_CA_FILE", cms::rpc::DEFAULT_TLS_CA_FILE);
  config.mtls_identity = optional_or(lookup, "CMS_MTLS_IDENTITY", "cms-generator");
  const auto budget = read_llm_budget_cap(lookup);
  if (!budget) {
    return std::unexpected(budget.error());
  }
  config.llm_budget_per_org = *budget;
  return config;
}

}  // namespace cms::generate
