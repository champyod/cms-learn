#include <cms/generate/sandbox.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <linux/filter.h>
#include <linux/audit.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace cms::generate {
namespace {

constexpr std::string_view CLEAN_PATH = "/usr/local/bin:/usr/bin:/bin";
constexpr int EXTRA_OUTPUT_FD = 3;
constexpr int NULL_FD = -1;
constexpr std::uint64_t BYTES_PER_MEBIBYTE = 1024ULL * 1024ULL;
constexpr std::uint64_t MAX_NSJAIL_MEBIBYTES = std::numeric_limits<std::uint64_t>::max() / BYTES_PER_MEBIBYTE;

#if defined(__x86_64__)
constexpr std::uint32_t NATIVE_AUDIT_ARCH = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr std::uint32_t NATIVE_AUDIT_ARCH = AUDIT_ARCH_AARCH64;
#elif defined(__i386__)
constexpr std::uint32_t NATIVE_AUDIT_ARCH = AUDIT_ARCH_I386;
#elif defined(__arm__)
constexpr std::uint32_t NATIVE_AUDIT_ARCH = AUDIT_ARCH_ARM;
#else
#error "the sandbox seccomp filter needs a native AUDIT_ARCH for this architecture"
#endif

constexpr std::uint32_t X32_SYSCALL_BIT = 0x40000000U;

struct DeniedCall {
  const char* name;
  std::uint32_t number;
};

auto denied_calls(bool allow_network, bool allow_file_writes) -> std::vector<DeniedCall> {
  auto calls = std::vector<DeniedCall>{};
  const auto add = [&calls](const char* name, std::uint32_t number) {
    calls.push_back(DeniedCall{.name = name, .number = number});
  };
#if defined(SYS_setsid)
  add("setsid", SYS_setsid);
#endif
#if defined(SYS_setpgid)
  add("setpgid", SYS_setpgid);
#endif
#if defined(SYS_kill)
  add("kill", SYS_kill);
#endif
#if defined(SYS_tkill)
  add("tkill", SYS_tkill);
#endif
#if defined(SYS_tgkill)
  add("tgkill", SYS_tgkill);
#endif
#if defined(SYS_ptrace)
  add("ptrace", SYS_ptrace);
#endif
#if defined(SYS_process_vm_writev)
  add("process_vm_writev", SYS_process_vm_writev);
#endif
#if defined(SYS_mount)
  add("mount", SYS_mount);
#endif
#if defined(SYS_umount2)
  add("umount2", SYS_umount2);
#endif
#if defined(SYS_pivot_root)
  add("pivot_root", SYS_pivot_root);
#endif
#if defined(SYS_chroot)
  add("chroot", SYS_chroot);
#endif
#if defined(SYS_unshare)
  add("unshare", SYS_unshare);
#endif
#if defined(SYS_setns)
  add("setns", SYS_setns);
#endif
#if defined(SYS_io_uring_setup)
  add("io_uring_setup", SYS_io_uring_setup);
#endif
#if defined(SYS_io_uring_enter)
  add("io_uring_enter", SYS_io_uring_enter);
#endif
#if defined(SYS_io_uring_register)
  add("io_uring_register", SYS_io_uring_register);
#endif
#if defined(SYS_unlink)
  add("unlink", SYS_unlink);
#endif
#if defined(SYS_unlinkat)
  add("unlinkat", SYS_unlinkat);
#endif
#if defined(SYS_rmdir)
  add("rmdir", SYS_rmdir);
#endif
#if defined(SYS_rename)
  add("rename", SYS_rename);
#endif
#if defined(SYS_renameat)
  add("renameat", SYS_renameat);
#endif
#if defined(SYS_renameat2)
  add("renameat2", SYS_renameat2);
#endif
#if defined(SYS_mkdir)
  add("mkdir", SYS_mkdir);
#endif
#if defined(SYS_mkdirat)
  add("mkdirat", SYS_mkdirat);
#endif
#if defined(SYS_symlink)
  add("symlink", SYS_symlink);
#endif
#if defined(SYS_symlinkat)
  add("symlinkat", SYS_symlinkat);
#endif
#if defined(SYS_link)
  add("link", SYS_link);
#endif
#if defined(SYS_linkat)
  add("linkat", SYS_linkat);
#endif
#if defined(SYS_chmod)
  add("chmod", SYS_chmod);
#endif
#if defined(SYS_fchmod)
  add("fchmod", SYS_fchmod);
#endif
#if defined(SYS_fchmodat)
  add("fchmodat", SYS_fchmodat);
#endif
#if defined(SYS_fchmodat2)
  add("fchmodat2", SYS_fchmodat2);
#endif
#if defined(SYS_chown)
  add("chown", SYS_chown);
#endif
#if defined(SYS_fchown)
  add("fchown", SYS_fchown);
#endif
#if defined(SYS_lchown)
  add("lchown", SYS_lchown);
#endif
#if defined(SYS_fchownat)
  add("fchownat", SYS_fchownat);
#endif
#if defined(SYS_truncate)
  add("truncate", SYS_truncate);
#endif
#if defined(SYS_ftruncate)
  add("ftruncate", SYS_ftruncate);
#endif
#if defined(SYS_utime)
  add("utime", SYS_utime);
#endif
#if defined(SYS_utimes)
  add("utimes", SYS_utimes);
#endif
#if defined(SYS_futimesat)
  add("futimesat", SYS_futimesat);
#endif
#if defined(SYS_utimensat)
  add("utimensat", SYS_utimensat);
#endif
#if defined(SYS_mknod)
  add("mknod", SYS_mknod);
#endif
#if defined(SYS_mknodat)
  add("mknodat", SYS_mknodat);
#endif
#if defined(SYS_setxattr)
  add("setxattr", SYS_setxattr);
#endif
#if defined(SYS_lsetxattr)
  add("lsetxattr", SYS_lsetxattr);
#endif
#if defined(SYS_fsetxattr)
  add("fsetxattr", SYS_fsetxattr);
#endif
#if defined(SYS_removexattr)
  add("removexattr", SYS_removexattr);
#endif
#if defined(SYS_lremovexattr)
  add("lremovexattr", SYS_lremovexattr);
#endif
#if defined(SYS_fremovexattr)
  add("fremovexattr", SYS_fremovexattr);
#endif
#if defined(SYS_openat2)
  add("openat2", SYS_openat2);
#endif
#if defined(SYS_open_by_handle_at)
  add("open_by_handle_at", SYS_open_by_handle_at);
#endif
  if (!allow_file_writes) {
#if defined(SYS_creat)
    add("creat", SYS_creat);
#endif
  }
  if (!allow_network) {
#if defined(SYS_socket)
    add("socket", SYS_socket);
#endif
#if defined(SYS_socketpair)
    add("socketpair", SYS_socketpair);
#endif
#if defined(SYS_connect)
    add("connect", SYS_connect);
#endif
#if defined(SYS_bind)
    add("bind", SYS_bind);
#endif
#if defined(SYS_listen)
    add("listen", SYS_listen);
#endif
#if defined(SYS_accept)
    add("accept", SYS_accept);
#endif
#if defined(SYS_accept4)
    add("accept4", SYS_accept4);
#endif
#if defined(SYS_sendto)
    add("sendto", SYS_sendto);
#endif
#if defined(SYS_recvfrom)
    add("recvfrom", SYS_recvfrom);
#endif
#if defined(SYS_sendmsg)
    add("sendmsg", SYS_sendmsg);
#endif
#if defined(SYS_recvmsg)
    add("recvmsg", SYS_recvmsg);
#endif
#if defined(SYS_sendmmsg)
    add("sendmmsg", SYS_sendmmsg);
#endif
#if defined(SYS_recvmmsg)
    add("recvmmsg", SYS_recvmmsg);
#endif
  }
  return calls;
}

auto now() -> std::chrono::steady_clock::time_point { return std::chrono::steady_clock::now(); }

auto executable_in_path(std::string_view name) -> std::filesystem::path {
  const auto* path = std::getenv("PATH");
  const auto search = path == nullptr ? std::string{CLEAN_PATH} : std::string{path};
  auto start = std::size_t{0};
  while (start <= search.size()) {
    const auto colon = search.find(':', start);
    const auto piece = search.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
    if (!piece.empty()) {
      const auto candidate = std::filesystem::path{piece} / std::string{name};
      if (::access(candidate.c_str(), X_OK) == 0) {
        return candidate;
      }
    }
    if (colon == std::string::npos) {
      break;
    }
    start = colon + 1;
  }
  return {};
}

auto resolve_executable(std::string_view program, const std::filesystem::path& working_directory)
    -> Result<std::filesystem::path> {
  if (program.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a sandboxed program needs an executable to run"));
  }
  if (program.find('/') != std::string_view::npos) {
    auto path = std::filesystem::path{program};
    if (path.is_relative() && !working_directory.empty()) {
      path = working_directory / path;
    }
    if (::access(path.c_str(), X_OK) != 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the sandboxed executable is not runnable: " + path.string()));
    }
    return path;
  }
  const auto found = executable_in_path(program);
  if (found.empty()) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandboxed executable \"" + std::string{program} +
                                           "\" is not on the deployment's PATH"));
  }
  return found;
}

auto resolve_nsjail(const SandboxLimits& limits) -> Result<std::optional<std::filesystem::path>> {
  if (!limits.nsjail_path.empty()) {
    if (::access(limits.nsjail_path.c_str(), X_OK) != 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the configured nsjail binary is not runnable: " +
                                             limits.nsjail_path.string()));
    }
    return std::optional<std::filesystem::path>{limits.nsjail_path};
  }
  if (const auto* configured = std::getenv("CMSLEARN_NSJAIL_PATH");
      configured != nullptr && configured[0] != '\0') {
    const auto path = std::filesystem::path{configured};
    if (::access(path.c_str(), X_OK) != 0) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the configured nsjail binary is not runnable: " + path.string()));
    }
    return std::optional<std::filesystem::path>{path};
  }
  const auto found = executable_in_path("nsjail");
  if (!found.empty()) {
    return std::optional<std::filesystem::path>{found};
  }
  if (limits.require_nsjail) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "untrusted model-written code requires nsjail and no nsjail binary is configured or present"));
  }
  return std::optional<std::filesystem::path>{};
}

auto mebibytes_for_nsjail(std::string_view limit_name, std::uint64_t bytes) -> Result<std::uint64_t> {
  const auto whole = bytes / BYTES_PER_MEBIBYTE;
  const auto rounded = whole + (bytes % BYTES_PER_MEBIBYTE == 0 ? 0 : 1);
  if (rounded > MAX_NSJAIL_MEBIBYTES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "the sandbox " + std::string{limit_name} + " limit exceeds nsjail's MiB rlimit range"));
  }
  return std::max<std::uint64_t>(1, rounded);
}

auto nsjail_arguments(const std::filesystem::path& nsjail, const std::filesystem::path& executable,
                      const std::vector<std::string>& arguments, const SandboxLimits& limits,
                      const SandboxIo& io) -> Result<std::vector<std::string>> {
  // nsjail's --rlimit_as and --rlimit_fsize multiply their argument by 1024*1024, so they take MiB.
  const auto address_space = mebibytes_for_nsjail("address space", limits.address_space_bytes);
  if (!address_space.has_value()) {
    return std::unexpected(address_space.error());
  }
  const auto file_size = mebibytes_for_nsjail("file size", limits.file_size_bytes);
  if (!file_size.has_value()) {
    return std::unexpected(file_size.error());
  }
  auto wrapped = std::vector<std::string>{
      nsjail.string(),
      "--quiet",
      "--mode",
      "o",
      "--clone_newnet",
      "--env",
      std::string{"PATH="} + std::string{CLEAN_PATH},
      "--seccomp_string",
      sandbox_seccomp_policy(limits.allow_network, limits.allow_file_writes),
      "--chroot",
      "/",
      "--cwd",
      io.working_directory.empty() ? std::string{"/"} : io.working_directory.string(),
      limits.allow_file_writes ? "--bindmount" : "--bindmount_ro",
      io.working_directory.empty() ? std::string{"/tmp"} : io.working_directory.string(),
      "--bindmount_ro",
      "/usr",
      "--bindmount_ro",
      "/lib",
      "--bindmount_ro",
      "/lib64",
      "--bindmount_ro",
      "/bin",
      "--bindmount_ro",
      "/etc",
      "--time_limit",
      std::to_string(std::max<std::int64_t>(
          1, std::chrono::duration_cast<std::chrono::seconds>(limits.wall_timeout).count())),
      "--rlimit_as",
      std::to_string(*address_space),
      "--rlimit_fsize",
      std::to_string(*file_size),
      "--rlimit_nofile",
      std::to_string(limits.open_files),
  };
  if (limits.enforce_process_limit) {
    wrapped.push_back("--rlimit_nproc");
    wrapped.push_back(std::to_string(limits.process_limit));
  }
  wrapped.push_back("--");
  wrapped.push_back(executable.string());
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    wrapped.push_back(arguments[index]);
  }
  return wrapped;
}

auto build_seccomp_filter(bool allow_network, bool allow_file_writes, bool abi_guard_only = false)
    -> std::vector<sock_filter> {
  auto filter = std::vector<sock_filter>{};
  const auto append = [&filter](std::uint16_t code, std::uint8_t jt, std::uint8_t jf, std::uint32_t k) {
    filter.push_back(sock_filter{.code = code, .jt = jt, .jf = jf, .k = k});
  };
  const auto deny = [&append](std::uint32_t number) {
    append(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, number);
    append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
  };
  append(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(seccomp_data, arch));
  append(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, NATIVE_AUDIT_ARCH);
  append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_KILL_PROCESS);
  append(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(seccomp_data, nr));
  append(BPF_ALU | BPF_AND | BPF_K, 0, 0, X32_SYSCALL_BIT);
  append(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 0);
  append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
  append(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(seccomp_data, nr));
  if (abi_guard_only) {
    append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
    return filter;
  }
  for (const auto& call : denied_calls(allow_network, allow_file_writes)) {
    deny(call.number);
  }
  if (!allow_file_writes) {
#if defined(SYS_open)
    append(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, static_cast<std::uint32_t>(SYS_open));
    append(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(seccomp_data, args) + sizeof(std::uint64_t));
    append(BPF_ALU | BPF_AND | BPF_K, 0, 0, O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND);
    append(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 0);
    append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
#endif
    append(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, static_cast<std::uint32_t>(SYS_openat));
    append(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(seccomp_data, args) + 2 * sizeof(std::uint64_t));
    append(BPF_ALU | BPF_AND | BPF_K, 0, 0, O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND);
    append(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 0);
    append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
  }
  append(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
  return filter;
}

struct ChildFiles {
  int input{NULL_FD};
  int output{NULL_FD};
  int error{NULL_FD};
  int extra{NULL_FD};
};

auto open_files(const SandboxIo& io, ChildFiles& files) -> Result<void> {
  auto input = ::open(io.stdin_path.empty() ? "/dev/null" : io.stdin_path.c_str(), O_RDONLY);
  if (input < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandbox stdin could not be opened: " + io.stdin_path.string()));
  }
  files.input = input;
  auto output = ::open(io.stdout_path.empty() ? "/dev/null" : io.stdout_path.c_str(),
                       O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (output < 0) {
    ::close(files.input);
    files.input = NULL_FD;
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandbox stdout could not be opened: " + io.stdout_path.string()));
  }
  files.output = output;
  auto error = ::open(io.stderr_path.empty() ? "/dev/null" : io.stderr_path.c_str(),
                      O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (error < 0) {
    ::close(files.input);
    ::close(files.output);
    files.input = NULL_FD;
    files.output = NULL_FD;
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandbox stderr could not be opened: " + io.stderr_path.string()));
  }
  files.error = error;
  if (!io.extra_output_path.empty()) {
    auto extra = ::open(io.extra_output_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (extra < 0) {
      ::close(files.input);
      ::close(files.output);
      ::close(files.error);
      files = ChildFiles{};
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the sandbox extra output could not be opened: " +
                                             io.extra_output_path.string()));
    }
    files.extra = extra;
  }
  return {};
}

void close_files(ChildFiles& files) {
  for (auto* fd : {&files.input, &files.output, &files.error, &files.extra}) {
    if (*fd >= 0) {
      ::close(*fd);
      *fd = NULL_FD;
    }
  }
}

auto make_limit(int resource, std::uint64_t value) -> bool {
  auto limit = rlimit{};
  limit.rlim_cur = static_cast<rlim_t>(value);
  limit.rlim_max = static_cast<rlim_t>(value);
  return ::setrlimit(resource, &limit) == 0;
}

auto status_outcome(int status) -> SandboxOutcome {
  auto outcome = SandboxOutcome{};
  if (WIFSIGNALED(status)) {
    outcome.is_signaled = true;
    outcome.signal = WTERMSIG(status);
    outcome.exit_code = -1;
  } else {
    outcome.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  return outcome;
}

}  // namespace

auto default_sandbox_limits() -> SandboxLimits {
  auto limits = SandboxLimits{};
  if (const auto* path = std::getenv("CMSLEARN_NSJAIL_PATH"); path != nullptr && path[0] != '\0') {
    limits.nsjail_path = path;
  }
  if (const auto* allow_baseline = std::getenv("CMSLEARN_SANDBOX_ALLOW_BASELINE_WITHOUT_NSJAIL");
      allow_baseline != nullptr && std::string_view{allow_baseline} == "1") {
    limits.require_nsjail = false;
  }
  return limits;
}

auto sandbox_seccomp_policy(bool allow_network, bool allow_file_writes) -> std::string {
  const auto calls = denied_calls(allow_network, allow_file_writes);
  auto policy = std::string{"POLICY cms_generator {\n  ERRNO(1) {\n"};
  for (std::size_t index = 0; index < calls.size(); ++index) {
    policy += "    ";
    policy += calls[index].name;
    policy += index + 1 == calls.size() ? "\n" : ",\n";
  }
  policy += "  }\n}\nUSE cms_generator DEFAULT ALLOW\n";
  return policy;
}

auto run_sandboxed(const std::vector<std::string>& arguments, const SandboxLimits& limits,
                   const SandboxIo& io, const SandboxStarted& on_started) -> Result<SandboxOutcome> {
  if (arguments.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a sandboxed program needs an executable to run"));
  }
  const auto executable = resolve_executable(arguments.front(), io.working_directory);
  if (!executable) {
    return std::unexpected(executable.error());
  }
  const auto nsjail = resolve_nsjail(limits);
  if (!nsjail) {
    return std::unexpected(nsjail.error());
  }
  const auto using_nsjail = nsjail->has_value();
  auto wrapped = std::vector<std::string>{};
  if (using_nsjail) {
    auto nsjail_args = nsjail_arguments(**nsjail, *executable, arguments, limits, io);
    if (!nsjail_args.has_value()) {
      return std::unexpected(nsjail_args.error());
    }
    wrapped = std::move(*nsjail_args);
  } else {
    wrapped.push_back(executable->string());
    for (std::size_t index = 1; index < arguments.size(); ++index) {
      wrapped.push_back(arguments[index]);
    }
  }
  auto argv = std::vector<char*>{};
  argv.reserve(wrapped.size() + 1);
  for (auto& argument : wrapped) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

  auto files = ChildFiles{};
  if (const auto opened = open_files(io, files); !opened) {
    return std::unexpected(opened.error());
  }
  const auto cleanup_files = [&files]() { close_files(files); };

  auto handshake = std::array<int, 2>{-1, -1};
  if (::pipe2(handshake.data(), O_CLOEXEC) != 0) {
    cleanup_files();
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandbox readiness pipe could not be created: " +
                                           std::string{std::strerror(errno)}));
  }
  const auto seccomp = build_seccomp_filter(limits.allow_network, limits.allow_file_writes, using_nsjail);
  auto nofile = rlimit{};
  (void)::getrlimit(RLIMIT_NOFILE, &nofile);
  const auto max_fds = static_cast<int>(std::min<std::uint64_t>(nofile.rlim_cur, 4096));
  const auto working_directory = io.working_directory;
  const auto parent = ::getpid();
  const auto child = ::fork();
  if (child < 0) {
    cleanup_files();
    ::close(handshake[0]);
    ::close(handshake[1]);
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandboxed child could not be forked: " +
                                           std::string{std::strerror(errno)}));
  }
  if (child == 0) {
    ::close(handshake[0]);
    const auto fail = [&handshake]() {
      const auto payload = std::array<char, 2>{'F', static_cast<char>(errno & 0x7f)};
      const auto written = ::write(handshake[1], payload.data(), payload.size());
      (void)written;
      ::_exit(127);
    };
    if (::setpgid(0, 0) != 0 || ::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != parent) {
      fail();
    }
    struct sigaction action {};
    action.sa_handler = SIG_DFL;
    for (const auto signal_number : {SIGTERM, SIGINT, SIGALRM, SIGPIPE, SIGHUP}) {
      (void)::sigaction(signal_number, &action, nullptr);
    }
    if (::dup2(files.input, STDIN_FILENO) < 0 || ::dup2(files.output, STDOUT_FILENO) < 0 ||
        ::dup2(files.error, STDERR_FILENO) < 0) {
      fail();
    }
    if (files.extra >= 0) {
      if (::dup2(files.extra, EXTRA_OUTPUT_FD) < 0) {
        fail();
      }
    }
    const auto original = std::array<int, 4>{files.input, files.output, files.error, files.extra};
    for (const auto fd : original) {
      if (fd >= 3 && fd != EXTRA_OUTPUT_FD) {
        ::close(fd);
      }
    }
    for (auto fd = 4; fd < max_fds; ++fd) {
      if (fd != handshake[1]) {
        ::close(fd);
      }
    }
    if (!working_directory.empty() && ::chdir(working_directory.c_str()) != 0) {
      fail();
    }
    if (!make_limit(RLIMIT_AS, limits.address_space_bytes) ||
        !make_limit(RLIMIT_FSIZE, limits.file_size_bytes) ||
        !make_limit(RLIMIT_NOFILE, limits.open_files) || !make_limit(RLIMIT_CORE, 0) ||
        !make_limit(RLIMIT_CPU, static_cast<std::uint64_t>(
                                    std::chrono::duration_cast<std::chrono::seconds>(limits.wall_timeout)
                                        .count()) +
                                    1ULL)) {
      fail();
    }
    if (limits.enforce_process_limit && !make_limit(RLIMIT_NPROC, limits.process_limit)) {
      fail();
    }
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
      fail();
    }
    if (!seccomp.empty()) {
      const auto program = sock_fprog{.len = static_cast<unsigned short>(seccomp.size()),
                                      .filter = const_cast<sock_filter*>(seccomp.data())};
      if (::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
        fail();
      }
    }
    auto environment = std::array<char*, 2>{const_cast<char*>("PATH=/usr/local/bin:/usr/bin:/bin"), nullptr};
    ::execve(argv[0], argv.data(), environment.data());
    fail();
  }
  cleanup_files();
  (void)::setpgid(child, child);
  ::close(handshake[1]);
  auto probe = std::array<char, 2>{0, 0};
  auto ready = false;
  auto bytes = std::size_t{0};
  while (true) {
    const auto got = ::read(handshake[0], probe.data() + bytes, probe.size() - bytes);
    if (got == 0) {
      ready = bytes == 0;
      break;
    }
    if (got < 0 && errno == EINTR) {
      continue;
    }
    if (got < 0) {
      break;
    }
    bytes += static_cast<std::size_t>(got);
    if (bytes == probe.size()) {
      break;
    }
  }
  ::close(handshake[0]);
  if (!ready) {
    (void)::kill(-child, SIGKILL);
    auto status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "the sandboxed child failed before exec (stage errno " +
            std::to_string(static_cast<int>(static_cast<unsigned char>(probe[1]))) + ")"));
  }
#if defined(SYS_pidfd_open)
  const auto descriptor = static_cast<int>(::syscall(SYS_pidfd_open, child, 0));
#else
  const auto descriptor = -1;
#endif
  const auto deadline = now() + limits.wall_timeout;
  if (on_started) {
    on_started(child);
  }
  auto timed_out = false;
  auto status = 0;
  auto reaped = false;
  while (!reaped) {
    auto info = siginfo_t{};
    const auto observed = ::waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT);
    if (observed == 0 && info.si_pid == child) {
      (void)::kill(-child, SIGKILL);
      while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
      }
      reaped = true;
      break;
    }
    const auto remaining = deadline - now();
    if (remaining <= std::chrono::steady_clock::duration::zero()) {
      timed_out = true;
      (void)::kill(-child, SIGKILL);
      while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
      }
      reaped = true;
      break;
    }
    if (descriptor >= 0) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
      const auto slice = static_cast<int>(std::min<std::int64_t>(left, 100));
      auto watch = ::pollfd{.fd = descriptor, .events = POLLIN, .revents = 0};
      if (::poll(&watch, 1, slice) < 0 && errno != EINTR) {
        break;
      }
    } else {
      const auto slice = std::chrono::milliseconds{
          std::max<std::int64_t>(1, std::min<std::int64_t>(
                                       std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count(), 10))};
      std::this_thread::sleep_for(slice);
    }
  }
  if (descriptor >= 0) {
    ::close(descriptor);
  }
  if (!reaped) {
    (void)::kill(-child, SIGKILL);
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the sandboxed child could not be reaped"));
  }
  auto outcome = status_outcome(status);
  outcome.is_timed_out = timed_out;
  return outcome;
}

}  // namespace cms::generate
