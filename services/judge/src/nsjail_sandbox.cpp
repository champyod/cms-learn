#include <cms/judge/nsjail_sandbox.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/judge/kafel.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {
namespace {

constexpr std::int64_t MILLIS_PER_SECOND = 1000;
constexpr std::int64_t RUN_PROCESS_LIMIT = 32;
constexpr std::int64_t CHECKER_PROCESS_LIMIT = 8;
constexpr std::uint32_t CGROUP_CPU_MS_PER_SECOND = 1000;

auto ceil_seconds(std::int64_t milliseconds) noexcept -> std::int64_t {
  if (milliseconds <= 0) {
    return 0;
  }
  return (milliseconds + MILLIS_PER_SECOND - 1) / MILLIS_PER_SECOND;
}

auto ceil_mebibytes(std::int64_t bytes) noexcept -> std::int64_t {
  if (bytes <= 0) {
    return 0;
  }
  return (bytes + BYTES_PER_MIB - 1) / BYTES_PER_MIB;
}

auto quote_textproto(std::string_view text) -> std::string {
  auto out = std::string{"\""};
  for (const char ch : text) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
  out.push_back('"');
  return out;
}

auto is_safe_path(std::string_view path) noexcept -> bool {
  if (path.empty() || path.front() != '/') {
    return false;
  }
  for (const char ch : path) {
    if (ch == '\n' || ch == '\r' || ch == '"' || ch == '\\' || ch == '\0') {
      return false;
    }
  }
  return path.find("..") == std::string_view::npos;
}

auto is_safe_relative_token(std::string_view token) noexcept -> bool {
  if (token.empty() || token.front() == '/') {
    return false;
  }
  for (const char ch : token) {
    if (ch == '\n' || ch == '\r' || ch == '"' || ch == '\\' || ch == '\0') {
      return false;
    }
  }
  return token.find("..") == std::string_view::npos;
}

}  // namespace

auto sandbox_role_token(SandboxRole role) noexcept -> std::string_view {
  switch (role) {
    case SandboxRole::compile:
      return "compile";
    case SandboxRole::run:
      return "run";
    case SandboxRole::checker:
      return "checker";
    case SandboxRole::interactor:
      return "interactor";
  }
  return "run";
}

auto build_resource_limits(SandboxRole role, const JobSandboxInputs& inputs) -> ResourceLimits {
  auto limits = ResourceLimits{};
  const auto is_compile = role == SandboxRole::compile;
  const auto memory_mb = is_compile ? inputs.compile_memory_limit_mb : inputs.memory_reserved_limit_mb;
  limits.address_space_bytes = static_cast<std::int64_t>(memory_mb) * BYTES_PER_MIB;
  if (is_compile) {
    limits.processes = inputs.rlimit_nproc;
  } else if (role == SandboxRole::run) {
    limits.processes = std::min<std::int64_t>(inputs.rlimit_nproc, RUN_PROCESS_LIMIT);
  } else {
    limits.processes = std::min<std::int64_t>(inputs.rlimit_nproc, CHECKER_PROCESS_LIMIT);
  }
  limits.file_size_bytes = is_compile ? inputs.max_binary_bytes : inputs.output_limit_bytes;
  limits.open_files = inputs.rlimit_nofile;
  const auto time_ms = is_compile ? inputs.compile_time_limit_ms : inputs.time_limit_ms;
  limits.cpu_time_seconds = ceil_seconds(time_ms) + 1;
  return limits;
}

auto render_nsjail_config(const SandboxSpec& spec) -> Result<std::string> {
  auto problems = std::vector<std::string>{};
  if (auto valid = wire::validate_job_id(spec.job_id); !valid.has_value()) {
    problems.push_back("job_id: " + valid.error().message);
  }
  if (spec.sandbox_profile_version.empty()) {
    problems.emplace_back("sandbox_profile_version is empty");
  }
  if (!is_safe_path(spec.rootfs_source) || !is_safe_path(spec.rootfs_target)) {
    problems.emplace_back("rootfs paths must be absolute without traversal");
  }
  if (!is_safe_path(spec.workdir)) {
    problems.emplace_back("workdir must be an absolute sandbox path");
  }
  if (!is_safe_path(spec.scratch_dir)) {
    problems.emplace_back("scratch_dir must be an absolute host path");
  }
  if (!is_safe_path(spec.executable)) {
    problems.emplace_back("executable must be an absolute sandbox path");
  }
  if (!spec.stdin_file.empty() && !is_safe_path(spec.stdin_file)) {
    problems.emplace_back("stdin_file must be an absolute host path without traversal");
  }
  if (!spec.network_isolated) {
    problems.emplace_back("network_isolated must stay true (clone_newnet)");
  }
  if (spec.limits.address_space_bytes <= 0 || spec.limits.processes <= 0 ||
      spec.limits.file_size_bytes <= 0 || spec.limits.open_files <= 0 ||
      spec.limits.cpu_time_seconds <= 0) {
    problems.emplace_back("all rlimits must be positive");
  }
  if (spec.time_limit_ms < MIN_WALL_CLOCK_MS) {
    problems.emplace_back("time_limit_ms must be positive");
  }
  if (spec.memory_limit_bytes <= 0) {
    problems.emplace_back("memory_limit_bytes must be positive");
  }
  if (spec.output_limit_bytes <= 0) {
    problems.emplace_back("output_limit_bytes must be positive");
  }
  if (spec.max_binary_bytes <= 0) {
    problems.emplace_back("max_binary_bytes must be positive");
  }
  if (spec.max_cpus == 0) {
    problems.emplace_back("max_cpus must be positive");
  }
  if (spec.outside_uid == 0 || spec.outside_gid == 0) {
    problems.emplace_back("outside_uid and outside_gid must be non-zero");
  }
  if (spec.inside_uid == 0 || spec.inside_gid == 0) {
    problems.emplace_back("inside_uid and inside_gid must be non-zero");
  }
  if (!spec.cgroupv2_mount.empty() && !is_safe_path(spec.cgroupv2_mount)) {
    problems.emplace_back("cgroupv2_mount must be an absolute path without traversal");
  }
  if (!spec.cgroup_mem_parent.empty() && !is_safe_relative_token(spec.cgroup_mem_parent)) {
    problems.emplace_back("cgroup_mem_parent must be a relative name without traversal");
  }
  auto kafel_name = validate_kafel_policy(spec.kafel_policy);
  if (!kafel_name.has_value()) {
    problems.push_back("kafel_policy: " + kafel_name.error().message);
  } else if (!kafel_forbids_network(spec.kafel_policy)) {
    problems.emplace_back("kafel_policy allows a network syscall");
  }
  for (const auto& mount : spec.extra_mounts) {
    if (!is_safe_path(mount.source) || !is_safe_path(mount.target)) {
      problems.emplace_back("extra mount paths must be absolute without traversal");
    }
    if (!mount.read_only) {
      problems.emplace_back("extra mounts must be read-only; only the scratch mount is writable");
    }
  }
  for (const auto& argument : spec.arguments) {
    if (argument.find('\0') != std::string::npos) {
      problems.emplace_back("arguments cannot contain NUL");
      break;
    }
  }
  if (!problems.empty()) {
    auto message = std::string{"invalid nsjail sandbox spec: "};
    for (std::size_t index = 0; index < problems.size(); ++index) {
      if (index > 0) {
        message += "; ";
      }
      message += problems[index];
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, message));
  }

  auto out = std::string{};
  out += "name: " + quote_textproto("cms-" + std::string{sandbox_role_token(spec.role)} + "-" +
                                     spec.job_id) + "\n";
  out += "mode: ONCE\n";
  out += "hostname: \"cms-jail\"\n";
  out += "cwd: " + quote_textproto(spec.workdir) + "\n";
  out += "clone_newnet: true\n";
  out += "clone_newuser: true\n";
  out += "uidmap { inside_id: \"" + std::to_string(spec.inside_uid) + "\" outside_id: \"" +
         std::to_string(spec.outside_uid) + "\" count: 1 }\n";
  out += "gidmap { inside_id: \"" + std::to_string(spec.inside_gid) + "\" outside_id: \"" +
         std::to_string(spec.outside_gid) + "\" count: 1 }\n";
  out += "clone_newns: true\n";
  out += "clone_newpid: true\n";
  out += "clone_newipc: true\n";
  out += "clone_newuts: true\n";
  out += "clone_newcgroup: true\n";
  out += "keep_env: false\n";
  out += "envar: \"PATH=/usr/local/bin:/usr/bin:/bin\"\n";
  out += "envar: " + quote_textproto("TMPDIR=" + spec.workdir) + "\n";
  out += "envar: " + quote_textproto("HOME=" + spec.workdir) + "\n";
  out += "mount { src: " + quote_textproto(spec.rootfs_source) +
         " dst: " + quote_textproto(spec.rootfs_target) + " is_bind: true rw: false }\n";
  out += "mount { src: " + quote_textproto(spec.scratch_dir) + " dst: " +
         quote_textproto(spec.workdir) + " is_bind: true rw: true }\n";
  for (const auto& mount : spec.extra_mounts) {
    out += "mount { src: " + quote_textproto(mount.source) + " dst: " +
           quote_textproto(mount.target) + " is_bind: true rw: false }\n";
  }
  // nsjail reads rlimit_as and rlimit_fsize in MiB, and applies rlimit_nproc only under the VALUE type.
  out += "rlimit_as: " + std::to_string(ceil_mebibytes(spec.limits.address_space_bytes)) + "\n";
  out += "rlimit_nproc: " + std::to_string(spec.limits.processes) + "\n";
  out += "rlimit_nproc_type: VALUE\n";
  out += "rlimit_fsize: " + std::to_string(ceil_mebibytes(spec.limits.file_size_bytes)) + "\n";
  out += "rlimit_nofile: " + std::to_string(spec.limits.open_files) + "\n";
  out += "rlimit_cpu: " + std::to_string(spec.limits.cpu_time_seconds) + "\n";
  out += "time_limit: " + std::to_string(ceil_seconds(spec.time_limit_ms)) + "\n";
  out += "max_cpus: " + std::to_string(spec.max_cpus) + "\n";
  if (spec.use_cgroupv2) {
    out += "use_cgroupv2: true\n";
    if (!spec.cgroupv2_mount.empty()) {
      out += "cgroupv2_mount: " + quote_textproto(spec.cgroupv2_mount) + "\n";
    }
    if (!spec.cgroup_mem_parent.empty()) {
      out += "cgroup_mem_parent: " + quote_textproto(spec.cgroup_mem_parent) + "\n";
    }
    out += "cgroup_mem_max: " + std::to_string(spec.memory_limit_bytes) + "\n";
    out += "cgroup_pids_max: " + std::to_string(spec.limits.processes) + "\n";
    out += "cgroup_cpu_ms_per_sec: " + std::to_string(CGROUP_CPU_MS_PER_SECOND) + "\n";
  }
  out += "seccomp_string: " + quote_textproto(spec.kafel_policy) + "\n";
  return out;
}

auto build_nsjail_argv(const std::string& config_path, const SandboxSpec& spec)
    -> Result<std::vector<std::string>> {
  if (config_path.empty() || config_path.find('\0') != std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "config_path is malformed"));
  }
  if (!is_safe_path(spec.executable)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "executable must be an absolute sandbox path"));
  }
  auto argv = std::vector<std::string>{};
  argv.reserve(4 + spec.arguments.size());
  argv.emplace_back(NSJAIL_BINARY);
  argv.emplace_back("--config");
  argv.push_back(config_path);
  argv.emplace_back("--");
  argv.push_back(spec.executable);
  for (const auto& argument : spec.arguments) {
    if (argument.find('\0') != std::string::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "arguments cannot contain NUL"));
    }
    argv.push_back(argument);
  }
  return argv;
}

}  // namespace cms::judge::nsjail
