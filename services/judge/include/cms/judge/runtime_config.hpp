#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/worker.hpp>

namespace cms::judge::runtime {

inline constexpr std::string_view DEFAULT_READY_FILE = "/run/cmslearn/judge-ready";
inline constexpr std::string_view NATS_CLIENT_NAME = "cms-judge";
inline constexpr std::uint32_t DEFAULT_CONCURRENCY = 1;
inline constexpr std::uint32_t MAX_CONCURRENCY = 64;

/// @brief Runtime role for `--mode nats`.
enum class JudgeRole : std::uint8_t { combined, broker, runner };

/// @brief Environment lookup used to load the production runtime configuration.
using EnvironmentLookup = std::function<std::string(std::string_view)>;

/// @brief Validated environment-derived configuration for `--mode nats`.
struct NatsModeConfig {
  JudgeRole role{JudgeRole::combined};
  std::uint32_t concurrency{DEFAULT_CONCURRENCY};
  NatsConfig nats;
  S3Config s3;
  std::string nsjail_config_dir;
  std::string nsjail_path;
  std::string cgroup_root;
  std::string scratch_root;
  std::string handoff_dir;
  std::uint32_t outside_uid{nsjail::DEFAULT_SANDBOX_OUTSIDE_UID};
  std::uint32_t outside_gid{nsjail::DEFAULT_SANDBOX_OUTSIDE_GID};
  std::int64_t ack_wait_ms{180'000};
  std::int32_t max_deliver{nsjail::DEFAULT_MAX_DELIVER};
  std::int64_t retry_delay_ms{nsjail::DEFAULT_RETRY_DELAY_MS};
  std::string ready_file;
};

/// @brief Full nats-mode runtime: validated environment config and worker configuration.
struct RuntimeConfig {
  NatsModeConfig nats_mode;
  nsjail::WorkerConfig worker;
};

/// @brief Parses `combined`, `broker`, or `runner`.
[[nodiscard]] auto parse_judge_role(std::string_view text) -> Result<JudgeRole>;

/// @brief Returns the lowercase token for a judge role.
[[nodiscard]] auto judge_role_token(JudgeRole role) noexcept -> std::string_view;

/// @brief Reads one environment variable from the process; empty when unset.
[[nodiscard]] auto process_environment(std::string_view name) -> std::string;

/// @brief Loads and validates `--mode nats` configuration, naming every missing or invalid key.
/// @param lookup Environment reader.
/// @param role_override Optional CLI `--role` override.
/// @param concurrency_override Optional CLI `--concurrency` override (0 means unset).
[[nodiscard]] auto load_runtime_config(const EnvironmentLookup& lookup,
                                       std::optional<JudgeRole> role_override = std::nullopt,
                                       std::uint32_t concurrency_override = 0)
    -> Result<RuntimeConfig>;

/// @brief Writes the readiness marker atomically, creating its parent directory.
[[nodiscard]] auto write_ready_file(const std::string& path) -> Result<void>;

/// @brief Removes a stale readiness marker; a missing marker is not an error.
void remove_ready_file(const std::string& path);

}  // namespace cms::judge::runtime
