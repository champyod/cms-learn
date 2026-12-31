#include <cms/rpc/config.hpp>

#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cms::rpc {
namespace {

void append_issue(std::string& errors, std::string_view issue) {
  if (!errors.empty()) {
    errors.append("; ");
  }
  errors.append(issue);
}

auto env_or(const EnvLookup& lookup, std::string_view name, std::string_view fallback)
    -> std::string {
  if (lookup) {
    if (auto value = lookup(name); value && !value->empty()) {
      return *value;
    }
  }
  return std::string(fallback);
}

auto system_lookup() -> EnvLookup {
  return [](std::string_view name) -> std::optional<std::string> {
    const std::string key{name};
    const char* value = std::getenv(key.c_str());
    if (value == nullptr) {
      return std::nullopt;
    }
    return std::string(value);
  };
}

auto is_service_char(char character) noexcept -> bool {
  return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
         character == '-';
}

auto is_host_char(char character) noexcept -> bool {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9') || character == '.' || character == '-' ||
         character == '_';
}

auto valid_service_name(std::string_view name) noexcept -> bool {
  if (name.empty() || name.size() > 63 || !((name.front() >= 'a') && (name.front() <= 'z'))) {
    return false;
  }
  for (const char character : name) {
    if (!is_service_char(character)) {
      return false;
    }
  }
  return true;
}

auto valid_text(std::string_view value, std::size_t max_bytes) noexcept -> bool {
  if (value.empty() || value.size() > max_bytes) {
    return false;
  }
  for (const char character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte < 0x20U || byte == 0x7FU) {
      return false;
    }
  }
  return true;
}

auto parse_port(std::string_view text) -> Result<std::uint16_t> {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "port is empty"));
  }
  unsigned int value = 0;
  for (const char character : text) {
    if (character < '0' || character > '9') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "port is not numeric"));
    }
    value = value * 10U + static_cast<unsigned int>(character - '0');
    if (value > 65535U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "port exceeds 65535"));
    }
  }
  return static_cast<std::uint16_t>(value);
}

auto parse_int_text(std::string_view text) -> std::optional<std::int64_t> {
  if (text.empty()) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

auto env_integer(const EnvLookup& lookup, std::string_view name, std::string& errors)
    -> std::optional<std::int64_t> {
  const auto raw = lookup(name);
  if (!raw || raw->empty()) {
    return std::nullopt;
  }
  const auto parsed = parse_int_text(*raw);
  if (!parsed) {
    append_issue(errors, std::string{name} + " must be a base-10 integer");
  }
  return parsed;
}

auto active_lookup(const EnvLookup& lookup) -> EnvLookup {
  return lookup ? lookup : system_lookup();
}

}  // namespace

auto resolve_sync_server_options(const SyncServerOptions& requested, const EnvLookup& lookup)
    -> Result<SyncServerOptions> {
  const auto env = active_lookup(lookup);
  std::string errors;
  auto pick = [&env, &errors](int explicit_value, std::string_view env_name,
                              int fallback) -> int {
    if (explicit_value > 0) {
      return explicit_value;
    }
    const auto from_env = env_integer(env, env_name, errors);
    if (from_env) {
      if (*from_env <= 0 || *from_env > 256) {
        append_issue(errors, std::string{env_name} + " must be in [1, 256]");
        return fallback;
      }
      return static_cast<int>(*from_env);
    }
    return fallback;
  };
  SyncServerOptions resolved;
  resolved.num_cqs = pick(requested.num_cqs, "CMS_RPC_NUM_CQS", DEFAULT_SYNC_NUM_CQS);
  resolved.min_pollers = pick(requested.min_pollers, "CMS_RPC_MIN_POLLERS", DEFAULT_SYNC_MIN_POLLERS);
  resolved.max_pollers = pick(requested.max_pollers, "CMS_RPC_MAX_POLLERS", DEFAULT_SYNC_MAX_POLLERS);
  if (resolved.num_cqs < 2 || resolved.num_cqs > 64) {
    append_issue(errors, "CMS_RPC_NUM_CQS must be in [2, 64]");
  }
  if (resolved.min_pollers < 1 || resolved.min_pollers > 64) {
    append_issue(errors, "CMS_RPC_MIN_POLLERS must be in [1, 64]");
  }
  if (resolved.max_pollers < resolved.min_pollers || resolved.max_pollers > 256) {
    append_issue(errors, "CMS_RPC_MAX_POLLERS must be >= CMS_RPC_MIN_POLLERS and <= 256");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid sync server options: " + errors));
  }
  return resolved;
}

auto parse_upstream_rpc_deadline_ms(const EnvLookup& lookup) -> Result<std::int64_t> {
  const auto env = active_lookup(lookup);
  const auto raw = env("CMS_RPC_UPSTREAM_DEADLINE_MS");
  if (!raw || raw->empty()) {
    return DEFAULT_UPSTREAM_RPC_DEADLINE_MS;
  }
  const auto parsed = parse_int_text(*raw);
  if (!parsed || *parsed < MIN_UPSTREAM_RPC_DEADLINE_MS || *parsed > MAX_UPSTREAM_RPC_DEADLINE_MS) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "CMS_RPC_UPSTREAM_DEADLINE_MS must be an integer in [100, 60000] milliseconds"));
  }
  return *parsed;
}

auto resolve_reflection_enabled(bool configured, const EnvLookup& lookup) -> Result<bool> {
  const auto env = active_lookup(lookup);
  const auto raw = env("CMS_RPC_ENABLE_REFLECTION");
  if (!raw || raw->empty()) {
    return configured;
  }
  if (*raw == "1" || *raw == "true" || *raw == "on") {
    return true;
  }
  if (*raw == "0" || *raw == "false" || *raw == "off") {
    return false;
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "CMS_RPC_ENABLE_REFLECTION must be 1/0/true/false"));
}

auto validate_listen_address(std::string_view address) -> Result<void> {
  if (address.empty() || address.size() > 255) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "listen address must be non-empty host:port"));
  }
  for (const char character : address) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte == 0x7FU) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "listen address contains whitespace or control bytes"));
    }
  }
  const auto colon = address.rfind(':');
  if (colon == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "listen address must carry an explicit :port"));
  }
  const auto host = address.substr(0, colon);
  const auto port_text = address.substr(colon + 1);
  if (host.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "listen address host is empty"));
  }
  if (host.front() == '[') {
    if (host.back() != ']' || host.size() < 3) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "bracketed IPv6 listen host is malformed"));
    }
    for (const char character : host.substr(1, host.size() - 2)) {
      const bool hex = (character >= '0' && character <= '9') ||
                       (character >= 'a' && character <= 'f') ||
                       (character >= 'A' && character <= 'F');
      if (!hex && character != ':' && character != '.') {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "bracketed IPv6 listen host has invalid bytes"));
      }
    }
  } else {
    for (const char character : host) {
      if (!is_host_char(character)) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "listen address host has invalid bytes"));
      }
    }
  }
  auto port = parse_port(port_text);
  if (!port) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, port.error().message));
  }
  return {};
}

auto service_from_peer_san(std::string_view raw_san) -> Result<std::string> {
  if (!raw_san.starts_with(MTLS_IDENTITY_PREFIX)) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "mTLS peer SAN must be cms-<service>"));
  }
  const auto service = raw_san.substr(MTLS_IDENTITY_PREFIX.size());
  if (!valid_service_name(service)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "mTLS peer SAN service name is malformed"));
  }
  return std::string(service);
}

auto peer_san_for_service(std::string_view service) -> std::string {
  return std::string(MTLS_IDENTITY_PREFIX) + std::string(service);
}

auto service_endpoint(const RuntimeConfig& config, std::string_view service) -> Result<std::string> {
  if (service == "auth") {
    if (!config.auth_endpoint.empty()) {
      return config.auth_endpoint;
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_AUTH_ENDPOINT is missing"));
  }
  if (service == "bank") {
    if (!config.bank_endpoint.empty()) {
      return config.bank_endpoint;
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "CMS_BANK_ENDPOINT is missing"));
  }
  if (service == "classroom") {
    if (!config.classroom_endpoint.empty()) {
      return config.classroom_endpoint;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_CLASSROOM_ENDPOINT is missing"));
  }
  if (service == "submission") {
    if (!config.submission_endpoint.empty()) {
      return config.submission_endpoint;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_SUBMISSION_ENDPOINT is missing"));
  }
  if (service == "control") {
    if (!config.control_endpoint.empty()) {
      return config.control_endpoint;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_CONTROL_ENDPOINT is missing"));
  }
  if (service == "gateway") {
    if (!config.gateway_endpoint.empty()) {
      return config.gateway_endpoint;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_GATEWAY_ENDPOINT is missing"));
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unknown service name"));
}

auto validate_runtime_config(const RuntimeConfig& config, const RuntimeConfigLoadOptions& options)
    -> Result<void> {
  std::string errors;
  if (!valid_service_name(config.service)) {
    append_issue(errors, "CMS_SERVICE must be a lowercase service name");
  }
  if (auto listen = validate_listen_address(config.listen_addr); !listen) {
    append_issue(errors, "CMS_GRPC_LISTEN_ADDR: " + listen.error().message);
  }
  if (config.mtls_cert_file.empty()) {
    append_issue(errors, "CMS_MTLS_CERT_FILE is missing");
  }
  if (config.mtls_key_file.empty()) {
    append_issue(errors, "CMS_MTLS_KEY_FILE is missing");
  }
  if (config.mtls_ca_file.empty()) {
    append_issue(errors, "CMS_MTLS_CA_FILE is missing");
  }
  if (config.mtls_identity.empty() || !service_from_peer_san(config.mtls_identity).has_value()) {
    append_issue(errors, "CMS_MTLS_IDENTITY must be cms-<service>");
  } else if (valid_service_name(config.service) &&
             config.mtls_identity != peer_san_for_service(config.service)) {
    append_issue(errors, "CMS_MTLS_IDENTITY must equal cms-<CMS_SERVICE>");
  }
  if (!valid_text(config.assertion_issuer, 128)) {
    append_issue(errors, "CMS_ASSERTION_ISSUER must be a non-empty token");
  }
  if (config.upstream_rpc_deadline_ms < MIN_UPSTREAM_RPC_DEADLINE_MS ||
      config.upstream_rpc_deadline_ms > MAX_UPSTREAM_RPC_DEADLINE_MS) {
    append_issue(errors, "CMS_RPC_UPSTREAM_DEADLINE_MS must be an integer in [100, 60000]");
  }
  if (options.require_database_url && config.database_url.empty()) {
    append_issue(errors, "DATABASE_URL is missing");
  }
  if (options.require_control_audit_database_url && config.control_audit_database_url.empty()) {
    append_issue(errors, "CMS_CONTROL_AUDIT_DATABASE_URL is missing");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid runtime config: " + errors));
  }
  return {};
}

auto load_runtime_config_from_env(const EnvLookup& lookup, const RuntimeConfigLoadOptions& options)
    -> Result<RuntimeConfig> {
  RuntimeConfig config;
  config.service = env_or(lookup, "CMS_SERVICE", "");
  config.listen_addr = env_or(lookup, "CMS_GRPC_LISTEN_ADDR", DEFAULT_LISTEN_ADDR);
  config.mtls_cert_file = env_or(lookup, "CMS_MTLS_CERT_FILE", DEFAULT_TLS_CERT_FILE);
  config.mtls_key_file = env_or(lookup, "CMS_MTLS_KEY_FILE", DEFAULT_TLS_KEY_FILE);
  config.mtls_ca_file = env_or(lookup, "CMS_MTLS_CA_FILE", DEFAULT_TLS_CA_FILE);
  config.mtls_identity = env_or(lookup, "CMS_MTLS_IDENTITY", "");
  if (config.mtls_identity.empty() && !config.service.empty()) {
    config.mtls_identity = peer_san_for_service(config.service);
  }
  config.database_url = env_or(lookup, "DATABASE_URL", "");
  config.control_audit_database_url = env_or(lookup, "CMS_CONTROL_AUDIT_DATABASE_URL", "");
  config.assertion_issuer = env_or(lookup, "CMS_ASSERTION_ISSUER", DEFAULT_ASSERTION_ISSUER_NAME);
  config.seal_master_key_file = env_or(lookup, "CMS_SEAL_MASTER_KEY_FILE", "");
  config.seal_master_key_id = env_or(lookup, "CMS_SEAL_MASTER_KEY_ID", "");
  config.seal_master_key_previous_file = env_or(lookup, "CMS_SEAL_MASTER_KEY_PREVIOUS_FILE", "");
  config.seal_master_key_previous_id = env_or(lookup, "CMS_SEAL_MASTER_KEY_PREVIOUS_ID", "");
  config.audit_checkpoint_signing_key_file =
      env_or(lookup, "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE", "");
  config.audit_checkpoint_signing_key_id =
      env_or(lookup, "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_ID", "");
  config.auth_endpoint = env_or(lookup, "CMS_AUTH_ENDPOINT", "");
  config.bank_endpoint = env_or(lookup, "CMS_BANK_ENDPOINT", "");
  config.classroom_endpoint = env_or(lookup, "CMS_CLASSROOM_ENDPOINT", "");
  config.submission_endpoint = env_or(lookup, "CMS_SUBMISSION_ENDPOINT", "");
  config.control_endpoint = env_or(lookup, "CMS_CONTROL_ENDPOINT", "");
  config.gateway_endpoint = env_or(lookup, "CMS_GATEWAY_ENDPOINT", "");
  const auto deadline = parse_upstream_rpc_deadline_ms(lookup);
  if (!deadline) {
    return std::unexpected(deadline.error());
  }
  config.upstream_rpc_deadline_ms = *deadline;
  if (auto valid = validate_runtime_config(config, options); !valid) {
    return std::unexpected(valid.error());
  }
  return config;
}

auto load_runtime_config(const RuntimeConfigLoadOptions& options) -> Result<RuntimeConfig> {
  return load_runtime_config_from_env(system_lookup(), options);
}

auto make_pg_pool_config(std::string_view dsn, std::size_t max_connections,
                         std::string_view application_name) -> Result<db::PoolConfig> {
  if (dsn.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "PostgreSQL DSN is empty"));
  }
  if (max_connections == 0 || max_connections > 1000) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "max_connections must be in [1, 1000]"));
  }
  if (!valid_text(application_name, 63)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "application_name must be 1..63 printable bytes"));
  }
  db::PoolConfig config;
  config.dsn = std::string(dsn);
  config.min_connections = 1;
  config.max_connections = max_connections;
  config.acquire_timeout_ms = 5000;
  config.statement_timeout_ms = 15000;
  config.application_name = std::string(application_name);
  return config;
}

auto load_pg_pool_config(const RuntimeConfig& config, bool audit_writer,
                         std::size_t max_connections, std::string_view application_name)
    -> Result<db::PoolConfig> {
  const auto& dsn = audit_writer ? config.control_audit_database_url : config.database_url;
  if (dsn.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        audit_writer ? "CMS_CONTROL_AUDIT_DATABASE_URL is missing" : "DATABASE_URL is missing"));
  }
  std::string name{application_name};
  if (name.empty()) {
    name = "cms-" + config.service;
    if (audit_writer) {
      name += "-audit";
    }
  }
  return make_pg_pool_config(dsn, max_connections, name);
}

}  // namespace cms::rpc
