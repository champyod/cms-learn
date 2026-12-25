#include <cms/auth/oidc_client.hpp>

#include <algorithm>
#include <fstream>

#include <cms/auth/json_lite.hpp>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_PROVIDER_FILE_BYTES = 256 * 1024;
constexpr std::size_t MAX_SECRET_FILE_BYTES = 4096;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto is_https_url(std::string_view url) noexcept -> bool {
  return url.size() > 8 && url.starts_with("https://") &&
         url.find('#') == std::string_view::npos &&
         url.find_first_of(" \t\r\n") == std::string_view::npos;
}

auto is_valid_identifier(std::string_view text) noexcept -> bool {
  if (text.empty() || text.size() > 64) {
    return false;
  }
  for (const char ch : text) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (!ok) {
      return false;
    }
  }
  return true;
}

auto is_valid_domain(std::string_view domain) noexcept -> bool {
  if (domain.empty() || domain.size() > 253 || domain.front() == '.' || domain.back() == '.' ||
      domain.find('.') == std::string_view::npos) {
    return false;
  }
  for (const char ch : domain) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.';
    if (!ok) {
      return false;
    }
  }
  return domain.find("..") == std::string_view::npos;
}

auto read_file_limited(std::string_view path, std::size_t max_bytes) -> Result<std::string> {
  std::ifstream in(std::string(path), std::ios::binary);
  if (!in) {
    return std::unexpected(invalid("unable to open configuration file"));
  }
  std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad() || data.size() > max_bytes) {
    return std::unexpected(invalid("configuration file unreadable or exceeds size limit"));
  }
  return data;
}

auto read_trimmed_secret(std::string_view path) -> Result<std::string> {
  auto data = read_file_limited(path, MAX_SECRET_FILE_BYTES);
  if (!data) {
    return std::unexpected(data.error());
  }
  while (!data->empty() && (data->back() == '\n' || data->back() == '\r' ||
                            data->back() == ' ' || data->back() == '\t')) {
    data->pop_back();
  }
  if (data->empty()) {
    return std::unexpected(invalid("OIDC client secret file is empty"));
  }
  return *data;
}

auto parse_domains(const JsonValue& item) -> Result<std::vector<std::string>> {
  const auto* domains = item.find("allowed_domains");
  if (domains == nullptr || !domains->is_array() || domains->array_value.empty() ||
      domains->array_value.size() > 32) {
    return std::unexpected(invalid("OIDC provider requires allowed_domains"));
  }
  std::vector<std::string> out;
  for (const auto& entry : domains->array_value) {
    if (!entry.is_string()) {
      return std::unexpected(invalid("OIDC allowed_domains entries must be strings"));
    }
    std::string domain = entry.string_value;
    std::transform(domain.begin(), domain.end(), domain.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (!is_valid_domain(domain)) {
      return std::unexpected(invalid("OIDC allowed_domains entry malformed"));
    }
    out.push_back(std::move(domain));
  }
  return out;
}

auto parse_scopes(const JsonValue& item) -> Result<std::vector<std::string>> {
  const auto* scopes = item.find("scopes");
  if (scopes == nullptr) {
    return std::vector<std::string>{"openid", "email", "profile"};
  }
  if (!scopes->is_array() || scopes->array_value.empty() || scopes->array_value.size() > 16) {
    return std::unexpected(invalid("OIDC provider scopes must be a non-empty array"));
  }
  std::vector<std::string> out;
  bool has_openid = false;
  for (const auto& entry : scopes->array_value) {
    if (!entry.is_string() || entry.string_value.empty() || entry.string_value.size() > 64) {
      return std::unexpected(invalid("OIDC scope entry malformed"));
    }
    has_openid = has_openid || entry.string_value == "openid";
    out.push_back(entry.string_value);
  }
  if (!has_openid) {
    return std::unexpected(invalid("OIDC scopes must include openid"));
  }
  return out;
}

auto parse_provider(const JsonValue& item) -> Result<OidcProviderRuntimeConfig> {
  if (!item.is_object()) {
    return std::unexpected(invalid("OIDC provider entry must be an object"));
  }
  OidcProviderRuntimeConfig cfg;
  auto provider_id = item.string_at("provider_id");
  auto issuer = item.string_at("issuer");
  auto client_id = item.string_at("client_id");
  auto auth_ep = item.string_at("authorization_endpoint");
  auto token_ep = item.string_at("token_endpoint");
  auto jwks_uri = item.string_at("jwks_uri");
  auto redirect_uri = item.string_at("redirect_uri");
  if (!provider_id || !issuer || !client_id || !auth_ep || !token_ep || !jwks_uri || !redirect_uri) {
    return std::unexpected(invalid("OIDC provider missing required field"));
  }
  if (!is_valid_identifier(*provider_id) || !is_https_url(*issuer) || !is_https_url(*auth_ep) ||
      !is_https_url(*token_ep) || !is_https_url(*jwks_uri) || !is_https_url(*redirect_uri) ||
      client_id->empty() || client_id->size() > 256) {
    return std::unexpected(invalid("OIDC provider has malformed identifier or HTTPS endpoint"));
  }
  cfg.provider_id = *provider_id;
  cfg.label = cfg.provider_id;
  if (const auto* label = item.find("label"); label != nullptr && label->is_string() &&
      !label->string_value.empty() && label->string_value.size() <= 128) {
    cfg.label = label->string_value;
  }
  cfg.issuer = *issuer;
  cfg.client_id = *client_id;
  cfg.authorization_endpoint = *auth_ep;
  cfg.token_endpoint = *token_ep;
  cfg.jwks_uri = *jwks_uri;
  cfg.redirect_uri = *redirect_uri;
  if (const auto* secret = item.find("client_secret"); secret != nullptr && secret->is_string()) {
    cfg.client_secret = secret->string_value;
  }
  if (const auto* secret_file = item.find("client_secret_file");
      secret_file != nullptr && secret_file->is_string() && !secret_file->string_value.empty()) {
    auto loaded = read_trimmed_secret(secret_file->string_value);
    if (!loaded) {
      return std::unexpected(loaded.error());
    }
    cfg.client_secret = std::move(*loaded);
  }
  auto domains = parse_domains(item);
  auto scopes = parse_scopes(item);
  if (!domains) {
    return std::unexpected(domains.error());
  }
  if (!scopes) {
    return std::unexpected(scopes.error());
  }
  cfg.allowed_domains = std::move(*domains);
  cfg.scopes = std::move(*scopes);
  return cfg;
}

}  // namespace

auto OidcProviderRuntimeConfig::to_library_config() const -> OidcProviderConfig {
  return OidcProviderConfig{provider_id, issuer, client_id, allowed_domains};
}

auto parse_oidc_providers(std::string_view json_text)
    -> Result<std::vector<OidcProviderRuntimeConfig>> {
  auto root = parse_json(json_text);
  if (!root || !root->is_object()) {
    return std::unexpected(invalid("OIDC providers document must be a JSON object"));
  }
  const auto* providers = root->find("providers");
  if (providers == nullptr || !providers->is_array() || providers->array_value.empty() ||
      providers->array_value.size() > 32) {
    return std::unexpected(invalid("OIDC providers document missing providers array"));
  }
  std::vector<OidcProviderRuntimeConfig> out;
  for (const auto& item : providers->array_value) {
    auto cfg = parse_provider(item);
    if (!cfg) {
      return std::unexpected(cfg.error());
    }
    if (std::any_of(out.begin(), out.end(), [&](const auto& existing) {
          return existing.provider_id == cfg->provider_id;
        })) {
      return std::unexpected(invalid("duplicate or invalid OIDC provider_id"));
    }
    out.push_back(std::move(*cfg));
  }
  return out;
}

auto load_oidc_providers_file(std::string_view path)
    -> Result<std::vector<OidcProviderRuntimeConfig>> {
  auto data = read_file_limited(path, MAX_PROVIDER_FILE_BYTES);
  if (!data) {
    return std::unexpected(data.error());
  }
  return parse_oidc_providers(*data);
}

auto url_encode_component(std::string_view text) -> std::string {
  constexpr char HEX[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size() + 8);
  for (const char ch : text) {
    const std::uint32_t uch = static_cast<unsigned char>(ch);
    const bool unreserved = (uch >= 'A' && uch <= 'Z') || (uch >= 'a' && uch <= 'z') ||
                            (uch >= '0' && uch <= '9') || uch == '-' || uch == '.' ||
                            uch == '_' || uch == '~';
    if (unreserved) {
      out.push_back(ch);
    } else {
      out.push_back('%');
      out.push_back(HEX[(uch >> 4U) & 0x0FU]);
      out.push_back(HEX[uch & 0x0FU]);
    }
  }
  return out;
}

auto build_oidc_authorize_url(const OidcProviderRuntimeConfig& config, std::string_view state,
                              std::string_view nonce, std::string_view pkce_challenge)
    -> Result<std::string> {
  if (!is_https_url(config.authorization_endpoint) || !is_valid_identifier(config.provider_id) ||
      config.client_id.empty() || config.redirect_uri.empty() || state.empty() || nonce.empty() ||
      pkce_challenge.size() < 43) {
    return std::unexpected(invalid("incomplete OIDC authorize parameters"));
  }
  std::string scope;
  for (const auto& item : config.scopes) {
    if (!scope.empty()) {
      scope.push_back(' ');
    }
    scope += item;
  }
  const char sep = config.authorization_endpoint.find('?') == std::string::npos ? '?' : '&';
  std::string url = config.authorization_endpoint + sep + "response_type=code" +
                    "&client_id=" + url_encode_component(config.client_id) +
                    "&redirect_uri=" + url_encode_component(config.redirect_uri) +
                    "&scope=" + url_encode_component(scope) +
                    "&state=" + url_encode_component(state) +
                    "&nonce=" + url_encode_component(nonce) +
                    "&code_challenge=" + url_encode_component(pkce_challenge) +
                    "&code_challenge_method=S256";
  return url;
}

auto exchange_oidc_code(OidcHttpClient& http, const OidcProviderRuntimeConfig& config,
                        std::string_view code, std::string_view redirect_uri,
                        std::string_view code_verifier) -> Result<OidcTokenExchange> {
  if (code.empty() || redirect_uri.empty() || code_verifier.empty()) {
    return std::unexpected(invalid("missing OIDC token exchange parameters"));
  }
  std::string form = "grant_type=authorization_code" +
                     std::string("&code=") + url_encode_component(code) +
                     "&redirect_uri=" + url_encode_component(redirect_uri) +
                     "&client_id=" + url_encode_component(config.client_id) +
                     "&code_verifier=" + url_encode_component(code_verifier);
  if (!config.client_secret.empty()) {
    form += "&client_secret=" + url_encode_component(config.client_secret);
  }
  auto response = http.post_form(config.token_endpoint, form);
  if (!response) {
    return std::unexpected(response.error());
  }
  if (response->status != 200) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "OIDC token endpoint returned non-200 status"));
  }
  auto root = parse_json(response->body);
  if (!root || !root->is_object()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC token response malformed"));
  }
  auto id_token = root->string_at("id_token");
  if (!id_token || id_token->empty() || id_token->size() > 32768) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC token response missing id_token"));
  }
  OidcTokenExchange out;
  out.id_token = std::move(*id_token);
  if (const auto* access = root->find("access_token"); access != nullptr && access->is_string()) {
    out.access_token = access->string_value;
  }
  return out;
}

}  // namespace cms::auth
