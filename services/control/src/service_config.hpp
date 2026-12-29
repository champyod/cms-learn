#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::control {

/// @brief Process environment consumed by the cms_control executable beyond the shared runtime config.
struct ControlServiceConfig {
  cms::rpc::RuntimeConfig runtime;
  std::string admin_socket_path;
  std::vector<std::uint32_t> admin_allowed_uids;
  std::vector<std::uint32_t> admin_allowed_gids;
  std::string admin_mtls_listen_addr{"127.0.0.1:8444"};
  std::vector<std::string> admin_ops_ro_sans;
  std::vector<std::string> admin_ops_admin_sans;
  std::string audit_database_url;
  std::size_t app_pool_max_connections{10};
  std::size_t audit_pool_max_connections{4};
};

/// @brief Derives the audit-writer DSN from the app DSN by swapping the PostgreSQL role.
/// @param app_dsn DATABASE_URL in URI or keyword/value form.
/// @return DSN carrying user `cms_control_audit_writer` with any embedded password stripped.
[[nodiscard]] auto derive_audit_writer_dsn(std::string_view app_dsn) -> Result<std::string>;

/// @brief Loads and validates the full control service environment from the process.
[[nodiscard]] auto load_control_service_config() -> Result<ControlServiceConfig>;

/// @brief Testable variant over an injected environment lookup.
[[nodiscard]] auto load_control_service_config_from_env(const cms::rpc::EnvLookup& lookup)
    -> Result<ControlServiceConfig>;

}  // namespace cms::control
