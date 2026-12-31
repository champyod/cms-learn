#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/process_supervisor.hpp>

namespace cms::generate {

inline constexpr std::string_view DEFAULT_READY_FILE = "/run/cmslearn/generator-ready";

/// @brief The daemon's own runtime settings: quotas, the worker command, and the readiness marker.
struct DaemonConfig {
  std::string worker_path;
  std::size_t max_concurrent{0};
  std::size_t max_concurrent_per_org{0};
  std::size_t max_llm_calls_per_org{0};
  std::size_t db_max_connections{0};
  std::chrono::milliseconds cancel_grace{DEFAULT_CANCEL_GRACE};
  std::string ready_file{DEFAULT_READY_FILE};
};

/// @brief Reads the daemon's settings from the environment and checks the worker command is executable.
///
/// @param lookup Reads one variable; injected so a test can supply a table instead of a process environment.
/// @return The configuration, or a refusal naming every missing or invalid key.
[[nodiscard]] auto read_daemon_config(const std::function<std::string(std::string_view)>& lookup)
    -> Result<DaemonConfig>;

/// @brief Checks that @p path names a regular executable file.
[[nodiscard]] auto validate_worker_executable(std::string_view path) -> Result<void>;

/// @brief Writes the readiness marker at @p path.
[[nodiscard]] auto write_ready_marker(std::string_view path) -> Result<void>;

/// @brief Removes the readiness marker at @p path, treating an absent marker as success.
[[nodiscard]] auto remove_ready_marker(std::string_view path) -> Result<void>;

}  // namespace cms::generate
