#include <cms/generate/config.hpp>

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
  std::string ModelConfig::*member;
};

constexpr auto REQUIRED_KEYS = std::array{
    RequiredKey{"CMSLEARN_DATABASE_URL", &ModelConfig::database_url},
    RequiredKey{"CMSLEARN_S3_ENDPOINT", &ModelConfig::store_endpoint},
    RequiredKey{"CMSLEARN_S3_REGION", &ModelConfig::store_region},
    RequiredKey{"CMSLEARN_S3_BUCKET", &ModelConfig::store_bucket},
    RequiredKey{"CMSLEARN_S3_ACCESS_KEY_ID", &ModelConfig::store_access_key_id},
    RequiredKey{"CMSLEARN_S3_SECRET_ACCESS_KEY", &ModelConfig::store_secret_access_key},
    RequiredKey{"CMSLEARN_CONTENT_ROOT", &ModelConfig::content_root},
    RequiredKey{"CMSLEARN_COMMIT", &ModelConfig::commit_id},
    RequiredKey{"CMSLEARN_SEAL_KEY", &ModelConfig::seal_key},
};

struct OptionalKey {
  std::string_view variable;
  std::string ModelConfig::*member;
};

constexpr auto OPTIONAL_KEYS = std::array{
    OptionalKey{"CMSLEARN_PROVER_COMMAND", &ModelConfig::prover_command},
    OptionalKey{"CMSLEARN_PROOF_MODEL", &ModelConfig::proof_model},
    OptionalKey{"CMSLEARN_BANK_ENDPOINT", &ModelConfig::bank_endpoint},
    OptionalKey{"CMSLEARN_CONTROL_ENDPOINT", &ModelConfig::control_endpoint},
    OptionalKey{"CMSLEARN_NATS_URL", &ModelConfig::nats_url},
};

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
  const auto text = lookup(LLM_BUDGET_VARIABLE);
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
    const auto value = lookup(key.variable);
    if (value.empty()) {
      missing.emplace_back(key.variable);
      continue;
    }
    config.*(key.member) = value;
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
  for (const auto& key : OPTIONAL_KEYS) {
    config.*(key.member) = lookup(key.variable);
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
