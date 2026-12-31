#include <cms/auth/auth_config.hpp>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string>

#include <cms/auth/oidc_client.hpp>
#include <cms/auth/seal_config.hpp>
#include <cms/authz/policy.hpp>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_OIDC_PROVIDERS = 32;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto env_value(std::string_view name) -> std::optional<std::string> {
  const std::string key(name);
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr) {
    return std::nullopt;
  }
  return std::string(raw);
}

auto env_or(std::string_view name, std::string_view fallback) -> std::string {
  auto value = env_value(name);
  return (value && !value->empty()) ? *value : std::string(fallback);
}

auto parse_bool_env(std::string_view name, bool fallback) -> Result<bool> {
  auto value = env_value(name);
  if (!value || value->empty()) {
    return fallback;
  }
  if (*value == "1" || *value == "true") {
    return true;
  }
  if (*value == "0" || *value == "false") {
    return false;
  }
  return std::unexpected(invalid(std::string(name) + " must be one of 1/0/true/false"));
}

auto parse_size_env(std::string_view name, std::size_t fallback, std::size_t min_value,
                    std::size_t max_value) -> Result<std::size_t> {
  auto value = env_value(name);
  if (!value || value->empty()) {
    return fallback;
  }
  std::size_t parsed = 0;
  const auto [ptr, ec] =
      std::from_chars(value->data(), value->data() + value->size(), parsed);
  if (ec != std::errc() || ptr != value->data() + value->size() || parsed < min_value ||
      parsed > max_value) {
    return std::unexpected(invalid(std::string(name) + " is out of range"));
  }
  return parsed;
}

auto split_comma_list(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t comma = text.find(',', pos);
    std::string_view part = comma == std::string_view::npos ? text.substr(pos)
                                                            : text.substr(pos, comma - pos);
    while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) {
      part.remove_prefix(1);
    }
    while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) {
      part.remove_suffix(1);
    }
    if (!part.empty()) {
      out.emplace_back(part);
    }
    if (comma == std::string_view::npos) {
      break;
    }
    pos = comma + 1;
  }
  return out;
}

auto parse_learner_caps() -> Result<std::vector<std::string>> {
  auto value = env_value("CMS_AUTH_DEFAULT_LEARNER_CAPS");
  if (!value) {
    return std::vector<std::string>{"content:read", "submission:read", "classroom:read"};
  }
  auto caps = split_comma_list(*value);
  if (auto mask = authz::parse_capability_mask(caps); !mask) {
    return std::unexpected(invalid("CMS_AUTH_DEFAULT_LEARNER_CAPS contains unknown capability"));
  }
  return caps;
}

auto valid_kid(std::string_view kid) noexcept -> bool {
  if (kid.empty() || kid.size() > 64) {
    return false;
  }
  for (const char ch : kid) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

auto load_oidc_providers() -> Result<std::vector<OidcProviderRuntimeConfig>> {
  auto path = env_value("CMS_AUTH_OIDC_PROVIDERS_FILE");
  if (!path || path->empty()) {
    return std::vector<OidcProviderRuntimeConfig>{};
  }
  auto providers = load_oidc_providers_file(*path);
  if (!providers) {
    return std::unexpected(invalid("CMS_AUTH_OIDC_PROVIDERS_FILE: " + providers.error().message));
  }
  if (providers->size() > MAX_OIDC_PROVIDERS) {
    return std::unexpected(invalid("CMS_AUTH_OIDC_PROVIDERS_FILE defines too many providers"));
  }
  return providers;
}

auto build_flow_config(const cms::rpc::RuntimeConfig& runtime) -> Result<AuthFlowConfig> {
  AuthFlowConfig flow;
  const std::string origin = env_or("CMS_AUTH_WEBAUTHN_ORIGIN", DEFAULT_WEBAUTHN_ORIGIN);
  auto host = host_from_https_origin(origin);
  if (!host) {
    return std::unexpected(invalid("CMS_AUTH_WEBAUTHN_ORIGIN must be an https:// origin URL"));
  }
  flow.webauthn_origin = origin;
  flow.webauthn_rp_id = env_or("CMS_AUTH_WEBAUTHN_RP_ID", *host);
  if (flow.webauthn_rp_id.find('/') != std::string::npos ||
      flow.webauthn_rp_id.find(' ') != std::string::npos || flow.webauthn_rp_id.empty()) {
    return std::unexpected(invalid("CMS_AUTH_WEBAUTHN_RP_ID is malformed"));
  }
  auto require_uv = parse_bool_env("CMS_AUTH_WEBAUTHN_REQUIRE_UV", true);
  if (!require_uv) {
    return std::unexpected(require_uv.error());
  }
  flow.webauthn_require_uv = *require_uv;
  flow.assertion_issuer = runtime.assertion_issuer;
  flow.oauth_audience = env_or("CMS_AUTH_OAUTH_AUDIENCE", DEFAULT_OAUTH_AUDIENCE);
  flow.signing_kid = env_or("CMS_AUTH_SIGNING_KID", DEFAULT_SIGNING_KID);
  if (!valid_kid(flow.signing_kid)) {
    return std::unexpected(invalid("CMS_AUTH_SIGNING_KID must be 1..64 lowercase alphanumeric or '-'"));
  }
  auto caps = parse_learner_caps();
  if (!caps) {
    return std::unexpected(caps.error());
  }
  flow.default_learner_caps = std::move(*caps);
  auto providers = load_oidc_providers();
  if (!providers) {
    return std::unexpected(providers.error());
  }
  flow.oidc_providers = std::move(*providers);
  return flow;
}

}  // namespace

auto host_from_https_origin(std::string_view origin) -> Result<std::string> {
  if (!origin.starts_with("https://") || origin.size() <= 8) {
    return std::unexpected(invalid("origin must start with https://"));
  }
  std::string_view rest = origin.substr(8);
  if (rest.find('@') != std::string_view::npos || rest.find('?') != std::string_view::npos ||
      rest.find('#') != std::string_view::npos) {
    return std::unexpected(invalid("origin contains forbidden URL components"));
  }
  const std::size_t slash = rest.find('/');
  if (slash != std::string_view::npos) {
    rest = rest.substr(0, slash);
  }
  const std::size_t colon = rest.find(':');
  if (colon != std::string_view::npos) {
    rest = rest.substr(0, colon);
  }
  if (rest.empty() || rest.size() > 253) {
    return std::unexpected(invalid("origin host is empty or too long"));
  }
  std::string host(rest);
  std::transform(host.begin(), host.end(), host.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  for (const char ch : host) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
    if (!ok) {
      return std::unexpected(invalid("origin host has invalid characters"));
    }
  }
  return host;
}

auto load_auth_service_config() -> Result<AuthServiceConfig> {
  cms::rpc::RuntimeConfigLoadOptions options;
  options.require_database_url = true;
  auto runtime = cms::rpc::load_runtime_config(options);
  if (!runtime) {
    return std::unexpected(runtime.error());
  }
  if (runtime->service != "auth") {
    return std::unexpected(invalid("CMS_SERVICE must be auth for the cms_auth executable"));
  }
  auto sealer = build_sealer_from_runtime(*runtime);
  if (!sealer) {
    return std::unexpected(sealer.error());
  }
  auto flow = build_flow_config(*runtime);
  if (!flow) {
    return std::unexpected(flow.error());
  }
  SessionConfig session;
  auto ttl = parse_size_env("CMS_AUTH_SESSION_TTL_SECONDS", DEFAULT_SESSION_TTL_SECONDS, 300,
                            30LL * 86400LL);
  if (!ttl) {
    return std::unexpected(ttl.error());
  }
  session.session_ttl_seconds = static_cast<std::int64_t>(*ttl);
  if (auto valid = session.validate(); !valid) {
    return std::unexpected(valid.error());
  }
  auto max_conns = parse_size_env("CMS_AUTH_DB_MAX_CONNECTIONS", DEFAULT_AUTH_DB_CONNECTIONS, 1, 20);
  if (!max_conns) {
    return std::unexpected(max_conns.error());
  }
  auto rate_limit = load_auth_rate_limit_config();
  if (!rate_limit) {
    return std::unexpected(rate_limit.error());
  }
  // Every peer service that verifies assertions or fetches JWKS from auth. The mint caller
  // allowlist stays narrow in oidc_paseto.hpp; being a JWKS peer does not grant minting.
  std::vector<std::string> callers{"cms-gateway", "cms-control", "cms-generator", "cms-submission",
                                  "cms-classroom", "cms-bank", "cms-auth"};
  return AuthServiceConfig{std::move(*runtime), std::move(*flow), session, std::move(*sealer),
                           *max_conns, std::move(callers), std::move(*rate_limit)};
}

}  // namespace cms::auth
