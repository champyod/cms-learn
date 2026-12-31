#include <cms/submission/nats_config.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>

namespace cms::submission {
namespace {

auto from_environment(std::string_view name) -> std::string {
  const auto* value = std::getenv(std::string{name}.c_str());
  return value == nullptr ? std::string{} : std::string{value};
}

auto first_non_empty(std::initializer_list<std::string_view> names) -> std::string {
  for (const auto name : names) {
    if (auto value = from_environment(name); !value.empty()) {
      return value;
    }
  }
  return {};
}

auto validate_token(std::string_view token, std::string_view field) -> Result<void> {
  if (token.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS " + std::string{field} + " is empty"));
  }
  for (const char ch : token) {
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "NATS " + std::string{field} + " contains whitespace"));
    }
  }
  return {};
}

}  // namespace

auto parse_nats_url(std::string_view url, std::string_view client_name) -> Result<NatsConfig> {
  auto config = NatsConfig{};
  config.client_name = std::string{client_name};
  auto rest = std::string_view{};
  if (url.starts_with("tls://")) {
    config.tls = true;
    rest = url.substr(6);
  } else if (url.starts_with("nats://")) {
    rest = url.substr(7);
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS URL must start with nats:// or tls://"));
  }
  if (rest.empty() || rest.find_first_of("?#/ \t\r\n") != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL is malformed"));
  }
  const auto at = rest.find('@');
  if (at != std::string_view::npos) {
    const auto credentials = rest.substr(0, at);
    const auto colon = credentials.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == credentials.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS URL credentials are malformed"));
    }
    config.username = std::string{credentials.substr(0, colon)};
    config.password = std::string{credentials.substr(colon + 1)};
    rest = rest.substr(at + 1);
  }
  if (rest.starts_with('[')) {
    const auto close = rest.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "NATS URL IPv6 host is malformed"));
    }
    config.host = std::string{rest.substr(1, close - 1)};
    if (close + 1 < rest.size()) {
      if (rest[close + 1] != ':') {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "NATS URL port is malformed"));
      }
      config.port = std::string{rest.substr(close + 2)};
    }
  } else {
    const auto colon = rest.rfind(':');
    if (colon != std::string_view::npos) {
      config.host = std::string{rest.substr(0, colon)};
      config.port = std::string{rest.substr(colon + 1)};
    } else {
      config.host = std::string{rest};
    }
  }
  if (auto valid = validate_token(config.host, "host"); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_token(config.client_name, "client name"); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (config.port.empty() || config.port.size() > 5 ||
      config.port.find_first_not_of("0123456789") != std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "NATS URL port is malformed"));
  }
  auto port = 0;
  const auto [ptr, ec] =
      std::from_chars(config.port.data(), config.port.data() + config.port.size(), port);
  if (ec != std::errc{} || ptr != config.port.data() + config.port.size() || port <= 0 ||
      port > 65535) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "NATS URL port is out of range"));
  }
  return config;
}

auto load_nats_config_from_env() -> Result<NatsConfig> {
  auto url = from_environment("CMS_NATS_URL");
  if (url.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_NATS_URL is not set"));
  }
  auto client_name = from_environment("CMS_NATS_CLIENT_NAME");
  if (client_name.empty()) {
    client_name = "cms-submission";
  }
  auto config = parse_nats_url(url, client_name);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  if (config->tls) {
    config->tls_ca_file =
        first_non_empty({"CMS_NATS_CA_FILE", "CMS_MTLS_CA_FILE", "CMS_S3_CA_FILE"});
    config->tls_cert_file = first_non_empty({"CMS_NATS_CERT_FILE", "CMS_MTLS_CERT_FILE"});
    config->tls_key_file = first_non_empty({"CMS_NATS_KEY_FILE", "CMS_MTLS_KEY_FILE"});
    config->tls_server_name = from_environment("CMS_NATS_SERVER_NAME");
  }
  return config;
}

auto to_nats_client_config(const NatsConfig& config) -> cms::bus::NatsClientConfig {
  auto out = cms::bus::NatsClientConfig{};
  out.host = config.host;
  auto port = 0;
  const auto [ptr, ec] =
      std::from_chars(config.port.data(), config.port.data() + config.port.size(), port);
  if (ec == std::errc{} && ptr == config.port.data() + config.port.size() && port > 0 &&
      port <= 65535) {
    out.port = static_cast<std::uint16_t>(port);
  }
  out.tls_enabled = config.tls;
  out.require_tls = config.tls;
  out.tls_ca_file = config.tls_ca_file;
  out.tls_cert_file = config.tls_cert_file;
  out.tls_key_file = config.tls_key_file;
  out.tls_server_name = config.tls_server_name;
  out.user = config.username;
  out.client_name = config.client_name;
  if (!config.username.empty()) {
    if (!config.password.empty()) {
      ::setenv("CMS_NATS_PASSWORD", config.password.c_str(), 1);
      out.password_env_name = "CMS_NATS_PASSWORD";
    } else if (auto password = from_environment("CMS_NATS_PASSWORD"); !password.empty()) {
      out.password_env_name = "CMS_NATS_PASSWORD";
    }
  }
  return out;
}

}  // namespace cms::submission
