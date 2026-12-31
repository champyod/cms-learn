#include <cms/bank/cache.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::bank {
namespace {

constexpr std::uint32_t DEFAULT_CACHE_TTL_SECONDS = 300;
constexpr std::size_t DEFAULT_CACHE_MAX_ENTRIES = 2048;
constexpr std::uint32_t MAX_CACHE_TTL_SECONDS = 86400;
constexpr std::size_t MAX_CACHE_MAX_ENTRIES = 1'000'000;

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

auto read_password_file(std::string_view path) -> Result<std::string> {
  std::ifstream input{std::string{path}};
  if (!input.is_open()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_PASSWORD_FILE cannot be opened"));
  }
  auto password = std::string{};
  std::getline(input, password);
  while (!password.empty() && (password.back() == '\r' || password.back() == '\n')) {
    password.pop_back();
  }
  if (password.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_PASSWORD_FILE is empty"));
  }
  return password;
}

auto parse_uint_env(std::string_view name, std::uint32_t fallback, std::uint32_t max_value)
    -> Result<std::uint32_t> {
  const auto text = from_environment(name);
  if (text.empty()) {
    return fallback;
  }
  auto value = 0U;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size() || value == 0 ||
      value > max_value) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       std::string{name} + " must be an integer in 1.." +
                                           std::to_string(max_value)));
  }
  return value;
}

auto parse_valkey_url(std::string_view url) -> Result<cms::cache::ValkeyConfig> {
  auto config = cms::cache::ValkeyConfig{};
  auto rest = std::string_view{};
  if (url.starts_with("rediss://")) {
    config.tls_enabled = true;
    rest = url.substr(9);
  } else if (url.starts_with("valkey://")) {
    config.tls_enabled = false;
    rest = url.substr(9);
  } else if (url.starts_with("redis://")) {
    config.tls_enabled = false;
    rest = url.substr(8);
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "CMS_VALKEY_URL must start with rediss://, valkey:// or redis://"));
  }
  if (rest.empty() || rest.find_first_of("?#/ \t\r\n") != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL is malformed"));
  }
  const auto at = rest.find('@');
  auto password_from_url = std::string{};
  if (at != std::string_view::npos) {
    const auto credentials = rest.substr(0, at);
    const auto colon = credentials.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == credentials.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL credentials are malformed"));
    }
    config.username = std::string{credentials.substr(0, colon)};
    password_from_url = std::string{credentials.substr(colon + 1)};
    rest = rest.substr(at + 1);
  }
  auto port = std::string{"6379"};
  if (rest.starts_with('[')) {
    const auto close = rest.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL IPv6 host is malformed"));
    }
    config.host = std::string{rest.substr(1, close - 1)};
    if (close + 1 < rest.size()) {
      if (rest[close + 1] != ':') {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL port is malformed"));
      }
      port = std::string{rest.substr(close + 2)};
    }
  } else {
    const auto colon = rest.rfind(':');
    if (colon != std::string_view::npos) {
      config.host = std::string{rest.substr(0, colon)};
      port = std::string{rest.substr(colon + 1)};
    } else {
      config.host = std::string{rest};
    }
  }
  auto parsed_port = 0U;
  const auto [ptr, ec] = std::from_chars(port.data(), port.data() + port.size(), parsed_port);
  if (ec != std::errc{} || ptr != port.data() + port.size() || parsed_port == 0 ||
      parsed_port > 65535) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL port is out of range"));
  }
  config.port = static_cast<std::uint16_t>(parsed_port);
  if (config.host.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL host is missing"));
  }
  if (config.tls_enabled) {
    config.tls_ca_file = first_non_empty({"CMS_VALKEY_CA_FILE", "CMS_MTLS_CA_FILE"});
    config.tls_cert_file = first_non_empty({"CMS_VALKEY_CERT_FILE", "CMS_MTLS_CERT_FILE"});
    config.tls_key_file = first_non_empty({"CMS_VALKEY_KEY_FILE", "CMS_MTLS_KEY_FILE"});
    config.tls_server_name = from_environment("CMS_VALKEY_SERVER_NAME");
  }
  auto password_file = from_environment("CMS_VALKEY_PASSWORD_FILE");
  auto password = password_file.empty()
                      ? Result<std::string>{from_environment("CMS_VALKEY_PASSWORD")}
                      : read_password_file(password_file);
  if (!password.has_value()) {
    return std::unexpected(password.error());
  }
  if (password->empty()) {
    *password = std::move(password_from_url);
  }
  if (password->empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "CMS_VALKEY_PASSWORD_FILE or CMS_VALKEY_PASSWORD is required"));
  }
  ::setenv("CMS_VALKEY_PASSWORD", password->c_str(), 1);
  config.password_env_name = "CMS_VALKEY_PASSWORD";
  return config;
}

auto task_cache_key(std::string_view task_id, std::int32_t task_version, std::string_view locale,
                    std::string_view locale_tag, bool preview) -> std::string {
  auto key = std::string{"task:"};
  key.append(task_id);
  key.push_back(':');
  key += std::to_string(task_version);
  key.push_back(':');
  key.append(locale);
  key.push_back(':');
  key.append(locale_tag);
  key.push_back(':');
  key.push_back(preview ? '1' : '0');
  return key;
}

auto mastery_cache_key(std::string_view principal_id) -> std::string {
  return std::string{"mastery:"} + std::string{principal_id};
}

}  // namespace

auto load_bank_valkey_config_from_env() -> Result<cms::cache::ValkeyConfig> {
  const auto url = from_environment("CMS_VALKEY_URL");
  if (url.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_VALKEY_URL is not set"));
  }
  auto config = parse_valkey_url(url);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  auto ttl = parse_uint_env("CMS_BANK_CACHE_TTL_SECONDS", DEFAULT_CACHE_TTL_SECONDS,
                            MAX_CACHE_TTL_SECONDS);
  if (!ttl.has_value()) {
    return std::unexpected(ttl.error());
  }
  auto max_entries = parse_uint_env(
      "CMS_BANK_CACHE_MAX_ENTRIES", static_cast<std::uint32_t>(DEFAULT_CACHE_MAX_ENTRIES),
      static_cast<std::uint32_t>(MAX_CACHE_MAX_ENTRIES));
  if (!max_entries.has_value()) {
    return std::unexpected(max_entries.error());
  }
  config->default_ttl_seconds = *ttl;
  config->max_entries = *max_entries;
  if (auto valid = cms::cache::validate_valkey_config(*config); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  return config;
}

BankCache::BankCache(cms::cache::ValkeyConfig config)
    : capacity_(config.max_entries == 0 ? 1 : config.max_entries),
      ttl_(std::chrono::seconds{config.default_ttl_seconds == 0 ? 1U : config.default_ttl_seconds}),
      cache_(std::move(config), capacity_) {}

auto BankCache::get_task(std::string_view task_id, std::int32_t task_version,
                         std::string_view locale, std::string_view locale_tag, bool preview)
    -> std::optional<std::string> {
  auto cached = cache_.get(BANK_CACHE_NAMESPACE,
                           task_cache_key(task_id, task_version, locale, locale_tag, preview));
  if (!cached.has_value() || !cached->has_value()) {
    return std::nullopt;
  }
  return std::move(*cached);
}

void BankCache::put_task(std::string_view task_id, std::int32_t task_version,
                         std::string_view locale, std::string_view locale_tag, bool preview,
                         std::string_view serialized) {
  static_cast<void>(cache_.put(
      BANK_CACHE_NAMESPACE, task_cache_key(task_id, task_version, locale, locale_tag, preview),
      serialized, ttl_));
}

auto BankCache::get_mastery(std::string_view principal_id) -> std::optional<std::string> {
  auto cached = cache_.get(BANK_CACHE_NAMESPACE, mastery_cache_key(principal_id));
  if (!cached.has_value() || !cached->has_value()) {
    return std::nullopt;
  }
  return std::move(*cached);
}

void BankCache::put_mastery(std::string_view principal_id, std::string_view serialized) {
  static_cast<void>(
      cache_.put(BANK_CACHE_NAMESPACE, mastery_cache_key(principal_id), serialized, ttl_));
}

void BankCache::invalidate_bank_namespace() {
  static_cast<void>(cache_.invalidate_namespace(BANK_CACHE_NAMESPACE));
}

void BankCache::invalidate_mastery(std::string_view principal_id) {
  static_cast<void>(cache_.invalidate(BANK_CACHE_NAMESPACE, mastery_cache_key(principal_id)));
}

void BankCache::invalidate_from_event(std::string_view cache_namespace,
                                      std::span<const std::string> keys) {
  if (cache_namespace != BANK_CACHE_NAMESPACE && cache_namespace != "cms:bank") {
    return;
  }
  if (keys.empty()) {
    invalidate_bank_namespace();
    return;
  }
  for (const auto& key : keys) {
    if (key.starts_with("cms:bank:")) {
      static_cast<void>(
          cache_.invalidate(BANK_CACHE_NAMESPACE, std::string_view{key}.substr(9)));
    } else {
      static_cast<void>(cache_.invalidate(BANK_CACHE_NAMESPACE, key));
    }
  }
}

auto BankCache::ping() -> Result<void> { return cache_.ping(); }

}  // namespace cms::bank
