#include <cms/auth/rate_limit.hpp>

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

namespace cms::auth {
namespace {

struct ParsedValkeyUrl {
  std::string host;
  std::uint16_t port{6379};
  bool tls{true};
  std::string user;
  std::string password;
};

auto env_value(const cms::rpc::EnvLookup& lookup, std::string_view name)
    -> std::optional<std::string> {
  if (lookup) {
    auto value = lookup(name);
    return (value && !value->empty()) ? value : std::nullopt;
  }
  const std::string key{name};
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::nullopt;
  }
  return std::string(raw);
}

auto parse_url(std::string_view url) -> Result<ParsedValkeyUrl> {
  ParsedValkeyUrl out;
  std::string_view rest;
  if (url.starts_with("rediss://")) {
    out.tls = true;
    rest = url.substr(9);
  } else if (url.starts_with("redis://")) {
    out.tls = false;
    rest = url.substr(8);
  } else {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_VALKEY_URL must use redis:// or rediss://"));
  }
  const auto at = rest.rfind('@');
  if (at != std::string_view::npos) {
    const auto userinfo = rest.substr(0, at);
    rest = rest.substr(at + 1);
    const auto colon = userinfo.find(':');
    out.user = std::string(userinfo.substr(0, colon));
    if (colon != std::string_view::npos) {
      out.password = std::string(userinfo.substr(colon + 1));
    }
  }
  const auto colon = rest.rfind(':');
  std::string_view host = rest;
  if (colon != std::string_view::npos) {
    host = rest.substr(0, colon);
    const auto port_text = rest.substr(colon + 1);
    std::uint32_t port = 0;
    const auto [ptr, ec] =
        std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (ec != std::errc{} || ptr != port_text.data() + port_text.size() || port == 0 ||
        port > 65535U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL port is invalid"));
    }
    out.port = static_cast<std::uint16_t>(port);
  }
  if (host.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL host is empty"));
  }
  out.host = std::string(host);
  return out;
}

auto read_password_file(const cms::rpc::EnvLookup& lookup) -> Result<std::string> {
  auto path = env_value(lookup, "CMS_VALKEY_PASSWORD_FILE");
  if (!path) {
    return std::string{};
  }
  std::ifstream in{*path, std::ios::binary};
  if (!in) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_VALKEY_PASSWORD_FILE is not readable"));
  }
  std::string value((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
    value.pop_back();
  }
  if (value.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_PASSWORD_FILE is empty"));
  }
  return value;
}

auto required_path(const cms::rpc::EnvLookup& lookup, std::string_view primary,
                   std::string_view fallback) -> Result<std::string> {
  if (auto value = env_value(lookup, primary)) {
    return *value;
  }
  if (auto value = env_value(lookup, fallback)) {
    return *value;
  }
  return std::unexpected(Error::make(
      ErrorCode::invalid_argument,
      std::string(primary) + " (or fallback " + std::string(fallback) + ") is required"));
}

}  // namespace

auto load_auth_rate_limit_config(const cms::rpc::EnvLookup& lookup) -> Result<AuthRateLimitConfig> {
  auto url_text = env_value(lookup, "CMS_VALKEY_URL");
  if (!url_text) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL is required"));
  }
  auto parsed = parse_url(*url_text);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  AuthRateLimitConfig config;
  config.valkey.host = parsed->host;
  config.valkey.port = parsed->port;
  config.valkey.tls_enabled = parsed->tls;
  config.valkey.default_ttl_seconds = 300;
  config.valkey.max_entries = 4096;
  auto ca = required_path(lookup, "CMS_VALKEY_CA_FILE", "CMS_MTLS_CA_FILE");
  if (!ca) {
    return std::unexpected(ca.error());
  }
  if (config.valkey.tls_enabled) {
    config.valkey.tls_ca_file = *ca;
  }
  auto cert = required_path(lookup, "CMS_VALKEY_CERT_FILE", "CMS_MTLS_CERT_FILE");
  if (!cert) {
    return std::unexpected(cert.error());
  }
  auto key = required_path(lookup, "CMS_VALKEY_KEY_FILE", "CMS_MTLS_KEY_FILE");
  if (!key) {
    return std::unexpected(key.error());
  }
  config.valkey.tls_cert_file = *cert;
  config.valkey.tls_key_file = *key;
  config.valkey.tls_server_name =
      env_value(lookup, "CMS_VALKEY_SERVER_NAME").value_or(parsed->host);
  config.valkey.username =
      env_value(lookup, "CMS_VALKEY_USERNAME").value_or(parsed->user);
  auto password = read_password_file(lookup);
  if (!password) {
    return std::unexpected(password.error());
  }
  std::string effective_password = *password;
  if (effective_password.empty()) {
    effective_password = parsed->password;
  }
  if (effective_password.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_VALKEY_PASSWORD_FILE is required for Valkey auth"));
  }
  setenv("CMS_AUTH_VALKEY_PASSWORD", effective_password.c_str(), 1);
  config.valkey.password_env_name = "CMS_AUTH_VALKEY_PASSWORD";
  if (auto valid = cms::cache::validate_valkey_config(config.valkey); !valid) {
    return std::unexpected(valid.error());
  }
  return config;
}

ValkeyAuthRateLimitBackend::ValkeyAuthRateLimitBackend(cms::cache::ValkeyConfig config)
    : client_(std::move(config)) {}

auto ValkeyAuthRateLimitBackend::check(std::string_view bucket_key, std::int64_t max_requests,
                                       std::chrono::milliseconds window)
    -> Result<cms::cache::RateLimitResult> {
  return client_.check_rate_limit(bucket_key, max_requests, window);
}

}  // namespace cms::auth
