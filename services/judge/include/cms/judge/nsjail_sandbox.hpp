#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::judge::nsjail {

inline constexpr std::string_view NSJAIL_BINARY = "nsjail";
inline constexpr std::int64_t BYTES_PER_MIB = 1024LL * 1024;
inline constexpr std::int64_t MIN_WALL_CLOCK_MS = 1;
inline constexpr std::uint32_t DEFAULT_SANDBOX_INSIDE_UID = 99999;
inline constexpr std::uint32_t DEFAULT_SANDBOX_INSIDE_GID = 99999;
inline constexpr std::uint32_t DEFAULT_SANDBOX_OUTSIDE_UID = 65534;
inline constexpr std::uint32_t DEFAULT_SANDBOX_OUTSIDE_GID = 65534;

enum class SandboxRole : std::uint8_t { compile, run, checker, interactor };

/// @brief Per-sandbox rlimits.
struct ResourceLimits {
  std::int64_t address_space_bytes{0};
  std::int64_t processes{0};
  std::int64_t file_size_bytes{0};
  std::int64_t open_files{0};
  std::int64_t cpu_time_seconds{0};
};

/// @brief A read-only or writable bind mount inside the sandbox.
struct MountSpec {
  std::string source;
  std::string target;
  bool read_only{true};
};

/// @brief Limits and wall-clock of a job used to derive sandbox resources.
struct JobSandboxInputs {
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t compile_time_limit_ms{0};
  std::int32_t compile_memory_limit_mb{0};
  std::int64_t output_limit_bytes{0};
  std::int64_t max_binary_bytes{0};
  std::int64_t rlimit_nproc{64};
  std::int64_t rlimit_nofile{64};
};

/// @brief Complete input for one nsjail invocation.
struct SandboxSpec {
  SandboxRole role{SandboxRole::run};
  std::string job_id;
  std::string sandbox_profile_version;
  std::string rootfs_source{"/"};
  std::string rootfs_target{"/"};
  std::string workdir{"/work"};
  std::string scratch_dir;
  std::string executable;
  std::vector<std::string> arguments;
  /// @brief Host input file bound to the sandbox stdin; empty inherits the runner stdin.
  std::string stdin_file{};
  std::vector<MountSpec> extra_mounts;
  ResourceLimits limits;
  std::int64_t time_limit_ms{0};
  std::int64_t memory_limit_bytes{0};
  std::int64_t output_limit_bytes{0};
  std::int64_t max_binary_bytes{0};
  std::string kafel_policy;
  bool network_isolated{true};
  std::uint32_t max_cpus{1};
  std::uint32_t inside_uid{DEFAULT_SANDBOX_INSIDE_UID};
  std::uint32_t inside_gid{DEFAULT_SANDBOX_INSIDE_GID};
  std::uint32_t outside_uid{DEFAULT_SANDBOX_OUTSIDE_UID};
  std::uint32_t outside_gid{DEFAULT_SANDBOX_OUTSIDE_GID};
  bool use_cgroupv2{true};
  std::string cgroupv2_mount;
  std::string cgroup_mem_parent;
};

/// @brief Returns the lowercase token for a sandbox role.
/// @param role Sandbox role.
/// @return `compile`, `run`, `checker`, or `interactor`.
[[nodiscard]] auto sandbox_role_token(SandboxRole role) noexcept -> std::string_view;

/// @brief Derives rlimits for a role from the job's compile and execution limits.
/// @param role Sandbox role.
/// @param inputs Job limits.
/// @return Positive rlimit values.
[[nodiscard]] auto build_resource_limits(SandboxRole role, const JobSandboxInputs& inputs)
    -> ResourceLimits;

/// @brief Renders the `nsjail` textproto config with clone_newnet, RO rootfs, scratch, rlimits, and seccomp_string.
/// @param spec Validated sandbox input.
/// @return Textproto config or `invalid_argument` naming every invalid field.
[[nodiscard]] auto render_nsjail_config(const SandboxSpec& spec) -> Result<std::string>;

/// @brief Builds the nsjail process argv that reads @p config_path and executes the sandboxed program.
/// @param config_path Path to the rendered textproto config.
/// @param spec Sandbox spec supplying the executable and its arguments.
/// @return Argv or `invalid_argument`.
[[nodiscard]] auto build_nsjail_argv(const std::string& config_path, const SandboxSpec& spec)
    -> Result<std::vector<std::string>>;

}  // namespace cms::judge::nsjail
