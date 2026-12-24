#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::rpc {

inline constexpr std::string_view DEFAULT_LISTEN_ADDR = "0.0.0.0:8443";
inline constexpr std::string_view DEFAULT_TLS_DIR = "/var/lib/cms-learn/tls";
inline constexpr std::string_view DEFAULT_TLS_CERT_FILE = "/var/lib/cms-learn/tls/tls.crt";
inline constexpr std::string_view DEFAULT_TLS_KEY_FILE = "/var/lib/cms-learn/tls/tls.key";
inline constexpr std::string_view DEFAULT_TLS_CA_FILE = "/var/lib/cms-learn/tls/ca.crt";
inline constexpr std::string_view DEFAULT_ASSERTION_ISSUER_NAME = "cms-auth";
inline constexpr std::string_view MTLS_IDENTITY_PREFIX = "cms-";
inline constexpr int DEFAULT_SYNC_NUM_CQS = 2;
inline constexpr int DEFAULT_SYNC_MIN_POLLERS = 2;
inline constexpr int DEFAULT_SYNC_MAX_POLLERS = 8;
inline constexpr std::int64_t DEFAULT_UPSTREAM_RPC_DEADLINE_MS = 5'000;
inline constexpr std::int64_t MIN_UPSTREAM_RPC_DEADLINE_MS = 100;
inline constexpr std::int64_t MAX_UPSTREAM_RPC_DEADLINE_MS = 60'000;

/// @brief gRPC sync server worker pool sizing; zero fields take the environment or defaults.
struct SyncServerOptions {
  int num_cqs{0};
  int min_pollers{0};
  int max_pollers{0};
};

/// @brief Process environment shared by every East-West service executable.
struct RuntimeConfig {
  std::string service;
  std::string listen_addr;
  std::string mtls_cert_file;
  std::string mtls_key_file;
  std::string mtls_ca_file;
  std::string mtls_identity;
  std::string database_url;
  std::string control_audit_database_url;
  std::string assertion_issuer;
  std::string seal_master_key_file;
  std::string seal_master_key_id;
  std::string seal_master_key_previous_file;
  std::string seal_master_key_previous_id;
  std::string audit_checkpoint_signing_key_file;
  std::string audit_checkpoint_signing_key_id;
  std::string auth_endpoint;
  std::string bank_endpoint;
  std::string classroom_endpoint;
  std::string submission_endpoint;
  std::string control_endpoint;
  std::string gateway_endpoint;
  std::int64_t upstream_rpc_deadline_ms{DEFAULT_UPSTREAM_RPC_DEADLINE_MS};
};

/// @brief Which required URLs the caller needs; absent ones fail loudly in one error.
struct RuntimeConfigLoadOptions {
  bool require_database_url{false};
  bool require_control_audit_database_url{false};
};

/// @brief Looks up one environment variable; nullopt when unset.
using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

/// @brief Resolves sync server worker sizing from explicit values, env, then safe defaults.
/// @param requested Per-field overrides; zero fields fall back to env then defaults.
/// @param lookup Environment lookup (system environment when empty).
/// @return Validated worker sizing or invalid_argument naming every bad key.
[[nodiscard]] auto resolve_sync_server_options(const SyncServerOptions& requested,
                                               const EnvLookup& lookup = {})
    -> Result<SyncServerOptions>;

/// @brief Reads `CMS_RPC_UPSTREAM_DEADLINE_MS` (default 5000, allowed 100..60000 ms).
[[nodiscard]] auto parse_upstream_rpc_deadline_ms(const EnvLookup& lookup = {})
    -> Result<std::int64_t>;

/// @brief Reads `CMS_RPC_ENABLE_REFLECTION` (1/0/true/false); unset keeps the configured value.
[[nodiscard]] auto resolve_reflection_enabled(bool configured, const EnvLookup& lookup = {})
    -> Result<bool>;

/// @brief Loads and validates the shared runtime environment.
/// @param options Required URL checks for the calling service.
/// @return Validated config or invalid_argument naming every invalid key.
[[nodiscard]] auto load_runtime_config(const RuntimeConfigLoadOptions& options = {})
    -> Result<RuntimeConfig>;

/// @brief Testable variant of load_runtime_config over an injected env lookup.
[[nodiscard]] auto load_runtime_config_from_env(const EnvLookup& lookup,
                                                const RuntimeConfigLoadOptions& options = {})
    -> Result<RuntimeConfig>;

/// @brief Validates a concrete env value map with the same rules as load_runtime_config.
[[nodiscard]] auto validate_runtime_config(const RuntimeConfig& config,
                                           const RuntimeConfigLoadOptions& options = {})
    -> Result<void>;

/// @brief Fail-loud validation of a gRPC listen address `host:port` or `[ipv6]:port`.
[[nodiscard]] auto validate_listen_address(std::string_view address) -> Result<void>;

/// @brief Strips the `cms-` prefix from a raw certificate SAN, accepting only `cms-<service>`.
[[nodiscard]] auto service_from_peer_san(std::string_view raw_san) -> Result<std::string>;

/// @brief Builds the raw certificate SAN `cms-<service>` for a bare service name.
[[nodiscard]] auto peer_san_for_service(std::string_view service) -> std::string;

/// @brief Returns the configured endpoint for a bare service name, or names the missing env key.
[[nodiscard]] auto service_endpoint(const RuntimeConfig& config, std::string_view service)
    -> Result<std::string>;

/// @brief Builds a validated PgPool configuration from a PostgreSQL DSN.
[[nodiscard]] auto make_pg_pool_config(std::string_view dsn, std::size_t max_connections,
                                       std::string_view application_name)
    -> Result<db::PoolConfig>;

/// @brief Builds a PgPool configuration from the runtime config (app or audit writer DSN).
[[nodiscard]] auto load_pg_pool_config(const RuntimeConfig& config, bool audit_writer,
                                       std::size_t max_connections,
                                       std::string_view application_name)
    -> Result<db::PoolConfig>;

}  // namespace cms::rpc
