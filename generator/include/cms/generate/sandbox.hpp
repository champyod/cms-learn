#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <sys/types.h>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief Resource and isolation limits applied to a model-written program or proof check.
struct SandboxLimits {
  std::chrono::milliseconds wall_timeout{30000};
  std::uint64_t address_space_bytes{1024ULL * 1024ULL * 1024ULL};
  std::uint64_t file_size_bytes{64ULL * 1024ULL * 1024ULL};
  std::uint64_t process_limit{64};
  /// @brief Whether `process_limit` is installed as `RLIMIT_NPROC`. `RLIMIT_NPROC` counts every task of the
  /// calling user, not this run's process tree, so a trusted tool that spawns its own helpers (the C++ compiler
  /// runs cc1plus, the assembler and the linker) clears it: on a uid that already owns more tasks than the limit
  /// (a CI runner account, a shared host) installing it makes the tool's own spawn fail with EAGAIN.
  bool enforce_process_limit{true};
  std::uint64_t open_files{64};
  bool allow_file_writes{false};
  bool allow_network{false};
  bool require_nsjail{true};
  std::filesystem::path nsjail_path{};
};

/// @brief File descriptors and working directory a sandboxed program receives.
struct SandboxIo {
  std::filesystem::path working_directory{};
  std::filesystem::path stdin_path{};
  std::filesystem::path stdout_path{};
  std::filesystem::path stderr_path{};
  std::filesystem::path extra_output_path{};
};

/// @brief How one sandboxed child ended.
struct SandboxOutcome {
  bool is_timed_out{false};
  bool is_signaled{false};
  int exit_code{0};
  int signal{0};
};

using SandboxStarted = std::function<void(pid_t)>;

/// @brief Reads the deployment's nsjail configuration from the environment.
///
/// `CMSLEARN_NSJAIL_PATH` names the binary. nsjail is required by default for untrusted model-written programs;
/// `CMSLEARN_SANDBOX_ALLOW_BASELINE_WITHOUT_NSJAIL=1` is the explicit, documented test/dev opt-out that permits
/// the baseline rlimit/seccomp/process-group sandbox when nsjail is absent.
[[nodiscard]] auto default_sandbox_limits() -> SandboxLimits;

/// @brief The nsjail `--seccomp_string` policy generated from the sandbox's deny set.
[[nodiscard]] auto sandbox_seccomp_policy(bool allow_network, bool allow_file_writes) -> std::string;

/// @brief Runs @p arguments under the sandbox standard: clean environment, rlimits, process group, seccomp,
/// parent-enforced wall timeout with SIGKILL, and nsjail when configured.
[[nodiscard]] auto run_sandboxed(const std::vector<std::string>& arguments, const SandboxLimits& limits,
                                 const SandboxIo& io, const SandboxStarted& on_started = {})
    -> Result<SandboxOutcome>;

}  // namespace cms::generate
