#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/worker.hpp>

namespace cms::judge::runtime {

inline constexpr std::string_view DEFAULT_READY_FILE = "/run/cmslearn/judge-ready";
inline constexpr std::string_view NATS_CLIENT_NAME = "cms-judge";

/// @brief Environment lookup used to load the production runtime configuration.
using EnvironmentLookup = std::function<std::string(std::string_view)>;

/// @brief Validated environment-derived configuration for `--mode nats`.
struct NatsModeConfig {
  NatsConfig nats;
  S3Config s3;
  std::string nsjail_config_dir;
  std::string nsjail_path;
  std::string cgroup_root;
  std::string scratch_root;
  std::int64_t ack_wait_ms{180'000};
  std::string ready_file;
};

/// @brief Full nats-mode runtime: validated environment config and worker configuration.
struct RuntimeConfig {
  NatsModeConfig nats_mode;
  nsjail::WorkerConfig worker;
};

/// @brief Reads one environment variable from the process; empty when unset.
[[nodiscard]] auto process_environment(std::string_view name) -> std::string;

/// @brief Loads and validates `--mode nats` configuration, naming every missing or invalid key.
[[nodiscard]] auto load_runtime_config(const EnvironmentLookup& lookup) -> Result<RuntimeConfig>;

/// @brief Writes the readiness marker atomically, creating its parent directory.
[[nodiscard]] auto write_ready_file(const std::string& path) -> Result<void>;

/// @brief Removes a stale readiness marker; a missing marker is not an error.
void remove_ready_file(const std::string& path);

}  // namespace cms::judge::runtime
