#include <cms/generate/sandbox.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <csignal>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include <cms/testing/scratch_directory.hpp>

namespace {

constexpr std::string_view PROBE_SOURCE = R"(#include <csignal>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(int argc, char** argv) {
  std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "env") {
    return std::getenv("CMSLEARN_SECRET") == nullptr ? 0 : 7;
  }
  if (mode == "net") {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    return (fd < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "write") {
    const int fd = ::open("written.txt", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    return (fd < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "append") {
    const int fd = ::open("victim.txt", O_WRONLY | O_APPEND);
    if (fd < 0) return 8;
    const auto written = ::write(fd, "x", 1);
    ::close(fd);
    return written == 1 ? 0 : 9;
  }
  if (mode == "x32") {
    const long answer = ::syscall(0x40000000L | SYS_getpid);
    return (answer < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "unlink") {
    return (::unlink("victim.txt") < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "truncate") {
    return (::truncate("victim.txt", 0) < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "rename") {
    return (::rename("victim.txt", "renamed.txt") < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "io_uring") {
    const long answer = ::syscall(SYS_io_uring_setup, 1, nullptr);
    return (answer < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "setsid") {
    return (::setsid() < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "setpgid") {
    return (::setpgid(0, 0) < 0 && errno == EPERM) ? 0 : 7;
  }
  if (mode == "setsidgroup") {
    const auto child = ::fork();
    if (child == 0) {
      (void)::setsid();
      while (true) ::pause();
    }
    std::printf("%d\n", static_cast<int>(child));
    std::fflush(stdout);
    while (true) ::pause();
  }
  if (mode == "rlimit") {
    rlimit lim{};
    if (::getrlimit(RLIMIT_NPROC, &lim) != 0) return 3;
    return lim.rlim_cur == 64 ? 0 : 4;
  }
  if (mode == "rlimit-value") {
    rlimit lim{};
    if (::getrlimit(RLIMIT_NPROC, &lim) != 0) return 3;
    std::printf("%llu\n", static_cast<unsigned long long>(lim.rlim_cur));
    return 0;
  }
  if (mode == "alarm") {
    std::signal(SIGALRM, SIG_IGN);
    std::signal(SIGTERM, SIG_IGN);
    while (true) ::pause();
  }
  if (mode == "forkgroup") {
    const auto child = ::fork();
    if (child == 0) {
      while (true) ::pause();
    }
    std::printf("%d\n", static_cast<int>(child));
    std::fflush(stdout);
    while (true) ::pause();
  }
  return 2;
}
)";

auto process_is_gone(pid_t pid) -> bool {
  const auto stat_path = std::filesystem::path{"/proc"} / std::to_string(pid) / "stat";
  auto error = std::error_code{};
  if (!std::filesystem::exists(stat_path, error)) {
    return true;
  }
  auto stream = std::ifstream{stat_path};
  auto text = std::string{};
  std::getline(stream, text);
  const auto close = text.rfind(')');
  if (close == std::string::npos || close + 2 >= text.size()) {
    return true;
  }
  const auto state = text[close + 2];
  return state == 'Z' || state == 'X';
}

struct CompiledProbe {
  std::filesystem::path directory;
  std::filesystem::path executable;
};

auto compile_probe() -> CompiledProbe {
  const auto scratch = cms::testing::scratch_directory("generator-sandbox-probe");
  std::filesystem::create_directories(scratch);
  std::ofstream{scratch / "probe.cpp"} << PROBE_SOURCE;
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{60};
  limits.allow_file_writes = true;
  limits.enforce_process_limit = false;
  const auto outcome = cms::generate::run_sandboxed(
      {"c++", "-std=c++17", "-O2", "-o", "probe", "probe.cpp"}, limits,
      cms::generate::SandboxIo{.working_directory = scratch,
                               .stdout_path = scratch / "compile.out",
                               .stderr_path = scratch / "compile.err"});
  REQUIRE(outcome.has_value());
  REQUIRE(outcome->exit_code == 0);
  if (!std::filesystem::exists(scratch / "probe")) {
    auto error_stream = std::ifstream{scratch / "compile.err"};
    const auto error_text = std::string{std::istreambuf_iterator<char>{error_stream},
                                         std::istreambuf_iterator<char>{}};
    UNSCOPED_INFO("probe was not produced; compiler said: " + error_text);
  }
  REQUIRE(std::filesystem::exists(scratch / "probe"));
  REQUIRE(::chmod((scratch / "probe").c_str(), 0755) == 0);
  REQUIRE(::access((scratch / "probe").c_str(), X_OK) == 0);
  return CompiledProbe{.directory = scratch, .executable = scratch / "probe"};
}

auto run_probe(const CompiledProbe& probe, std::string_view mode,
               const cms::generate::SandboxLimits& limits,
               const std::filesystem::path& tag)
    -> cms::Result<cms::generate::SandboxOutcome> {
  return cms::generate::run_sandboxed(
      {probe.executable.string(), std::string{mode}}, limits,
      cms::generate::SandboxIo{.working_directory = probe.directory,
                               .stdout_path = probe.directory / (tag.string() + ".out"),
                               .stderr_path = probe.directory / (tag.string() + ".err")});
}

}  // namespace

TEST_CASE("a sandboxed model program sees no worker environment and cannot open a network socket or write files",
          "[sandbox]") {
  const auto probe = compile_probe();
  ::setenv("CMSLEARN_SECRET", "top-secret", 1);
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{5};

  const auto env = run_probe(probe, "env", limits, "env");
  REQUIRE(env.has_value());
  CHECK_FALSE(env->is_signaled);
  CHECK(env->exit_code == 0);

  const auto net = run_probe(probe, "net", limits, "net");
  REQUIRE(net.has_value());
  CHECK_FALSE(net->is_signaled);
  CHECK(net->exit_code == 0);

  const auto write = run_probe(probe, "write", limits, "write");
  REQUIRE(write.has_value());
  CHECK_FALSE(write->is_signaled);
  CHECK(write->exit_code == 0);
  CHECK_FALSE(std::filesystem::exists(probe.directory / "written.txt"));
}

TEST_CASE("the sandbox installs its rlimits and kills an alarm-ignoring child and its group from the parent",
          "[sandbox]") {
  const auto probe = compile_probe();
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::milliseconds{200};
  limits.process_limit = 64;

  const auto rlimit = run_probe(probe, "rlimit", limits, "rlimit");
  REQUIRE(rlimit.has_value());
  CHECK(rlimit->exit_code == 0);

  const auto started = std::chrono::steady_clock::now();
  const auto alarm = run_probe(probe, "alarm", limits, "alarm");
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  REQUIRE(alarm.has_value());
  CHECK(alarm->is_timed_out);
  CHECK(alarm->is_signaled);
  CHECK(alarm->signal == SIGKILL);
  CHECK(elapsed < std::chrono::milliseconds{2000});

  auto forking_limits = limits;
  forking_limits.enforce_process_limit = false;
  const auto forked = run_probe(probe, "forkgroup", forking_limits, "forkgroup");
  REQUIRE(forked.has_value());
  CHECK(forked->is_timed_out);
  auto stream = std::ifstream{probe.directory / "forkgroup.out"};
  auto grandchild = 0;
  REQUIRE(static_cast<bool>(stream >> grandchild));
  REQUIRE(grandchild > 0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
  while (!process_is_gone(static_cast<pid_t>(grandchild)) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  CHECK(process_is_gone(static_cast<pid_t>(grandchild)));
}

TEST_CASE("a toolchain invocation leaves the per-user process limit to the caller", "[sandbox]") {
  const auto probe = compile_probe();
  auto parent = rlimit{};
  REQUIRE(::getrlimit(RLIMIT_NPROC, &parent) == 0);

  auto program = cms::generate::default_sandbox_limits();
  program.wall_timeout = std::chrono::seconds{5};
  const auto capped = run_probe(probe, "rlimit", program, "rlimit");
  REQUIRE(capped.has_value());
  CHECK(capped->exit_code == 0);

  auto tool = cms::generate::default_sandbox_limits();
  tool.wall_timeout = std::chrono::seconds{5};
  tool.allow_file_writes = true;
  tool.enforce_process_limit = false;
  const auto inherited = run_probe(probe, "rlimit-value", tool, "rlimit-value");
  REQUIRE(inherited.has_value());
  CHECK(inherited->exit_code == 0);
  auto stream = std::ifstream{probe.directory / "rlimit-value.out"};
  auto value = 0ULL;
  REQUIRE(static_cast<bool>(stream >> value));
  CHECK(value == static_cast<unsigned long long>(parent.rlim_cur));
}

TEST_CASE("an untrusted program fails closed when nsjail is required and unavailable", "[sandbox]") {
  auto limits = cms::generate::default_sandbox_limits();
  limits.require_nsjail = true;
  limits.nsjail_path.clear();
  const auto missing = cms::generate::run_sandboxed(
      {"/bin/sh", "-c", "exit 0"}, limits, cms::generate::SandboxIo{});
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("nsjail") != std::string::npos);

  limits.nsjail_path = "/nonexistent/nsjail";
  const auto broken = cms::generate::run_sandboxed(
      {"/bin/sh", "-c", "exit 0"}, limits, cms::generate::SandboxIo{});
  REQUIRE(!broken.has_value());
  CHECK(broken.error().message.find("not runnable") != std::string::npos);
}

TEST_CASE("a sandboxed program that cannot be executed is refused before any child runs", "[sandbox]") {
  auto limits = cms::generate::default_sandbox_limits();
  const auto missing = cms::generate::run_sandboxed(
      {"/nonexistent/model-program"}, limits, cms::generate::SandboxIo{});
  REQUIRE(!missing.has_value());
  CHECK(missing.error().message.find("not runnable") != std::string::npos);
}

TEST_CASE("the sandbox denies destructive file syscalls, process-group escape and io_uring", "[sandbox]") {
  const auto probe = compile_probe();
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{5};
  const auto victim = probe.directory / "victim.txt";

  std::ofstream{victim} << "keep me\n";
  const auto unlink = run_probe(probe, "unlink", limits, "unlink");
  REQUIRE(unlink.has_value());
  CHECK_FALSE(unlink->is_signaled);
  CHECK(unlink->exit_code == 0);
  CHECK(std::filesystem::exists(victim));

  const auto truncate = run_probe(probe, "truncate", limits, "truncate");
  REQUIRE(truncate.has_value());
  CHECK_FALSE(truncate->is_signaled);
  CHECK(truncate->exit_code == 0);
  CHECK(std::filesystem::file_size(victim) > 0);

  const auto rename = run_probe(probe, "rename", limits, "rename");
  REQUIRE(rename.has_value());
  CHECK_FALSE(rename->is_signaled);
  CHECK(rename->exit_code == 0);
  CHECK(std::filesystem::exists(victim));
  CHECK_FALSE(std::filesystem::exists(probe.directory / "renamed.txt"));

  const auto uring = run_probe(probe, "io_uring", limits, "io_uring");
  REQUIRE(uring.has_value());
  CHECK_FALSE(uring->is_signaled);
  CHECK(uring->exit_code == 0);

  const auto setsid = run_probe(probe, "setsid", limits, "setsid");
  REQUIRE(setsid.has_value());
  CHECK_FALSE(setsid->is_signaled);
  CHECK(setsid->exit_code == 0);
  const auto setpgid = run_probe(probe, "setpgid", limits, "setpgid");
  REQUIRE(setpgid.has_value());
  CHECK_FALSE(setpgid->is_signaled);
  CHECK(setpgid->exit_code == 0);
}

TEST_CASE("a forked grandchild cannot escape the killed process group with setsid", "[sandbox]") {
  const auto probe = compile_probe();
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::milliseconds{200};
  limits.enforce_process_limit = false;
  const auto forked = run_probe(probe, "setsidgroup", limits, "setsidgroup");
  REQUIRE(forked.has_value());
  CHECK(forked->is_timed_out);
  auto stream = std::ifstream{probe.directory / "setsidgroup.out"};
  auto grandchild = 0;
  REQUIRE(static_cast<bool>(stream >> grandchild));
  REQUIRE(grandchild > 0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
  while (!process_is_gone(static_cast<pid_t>(grandchild)) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  CHECK(process_is_gone(static_cast<pid_t>(grandchild)));
}

TEST_CASE("the default sandbox policy requires nsjail and fails closed when it is absent", "[sandbox]") {
  ::unsetenv("CMSLEARN_SANDBOX_ALLOW_BASELINE_WITHOUT_NSJAIL");
  ::unsetenv("CMSLEARN_NSJAIL_PATH");
  const auto limits = cms::generate::default_sandbox_limits();
  CHECK(limits.require_nsjail);
  const auto refused = cms::generate::run_sandboxed({"/bin/sh", "-c", "exit 0"}, limits,
                                                    cms::generate::SandboxIo{});
  ::setenv("CMSLEARN_SANDBOX_ALLOW_BASELINE_WITHOUT_NSJAIL", "1", 1);
  REQUIRE(!refused.has_value());
  CHECK(refused.error().message.find("nsjail") != std::string::npos);
}

TEST_CASE("destructive file syscalls stay denied when the sandbox allows file writes", "[sandbox]") {
  const auto probe = compile_probe();
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{5};
  limits.allow_file_writes = true;
  const auto victim = probe.directory / "victim.txt";
  std::ofstream{victim} << "keep me\n";

  const auto append = run_probe(probe, "append", limits, "append");
  REQUIRE(append.has_value());
  CHECK_FALSE(append->is_signaled);
  CHECK(append->exit_code == 0);
  const auto unlink = run_probe(probe, "unlink", limits, "unlink-writable");
  REQUIRE(unlink.has_value());
  CHECK_FALSE(unlink->is_signaled);
  CHECK(unlink->exit_code == 0);
  CHECK(std::filesystem::exists(victim));
  const auto truncate = run_probe(probe, "truncate", limits, "truncate-writable");
  REQUIRE(truncate.has_value());
  CHECK_FALSE(truncate->is_signaled);
  CHECK(truncate->exit_code == 0);
  const auto rename = run_probe(probe, "rename", limits, "rename-writable");
  REQUIRE(rename.has_value());
  CHECK_FALSE(rename->is_signaled);
  CHECK(rename->exit_code == 0);
  CHECK(std::filesystem::exists(victim));
  CHECK_FALSE(std::filesystem::exists(probe.directory / "renamed.txt"));
}

TEST_CASE("the sandbox rejects x32/compat syscall numbers and validates the native architecture", "[sandbox]") {
  const auto probe = compile_probe();
  auto limits = cms::generate::default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{5};
  const auto x32 = run_probe(probe, "x32", limits, "x32");
  if (!x32) {
    UNSCOPED_INFO(x32.error().message);
  }
  REQUIRE(x32.has_value());
  CHECK_FALSE(x32->is_signaled);
  CHECK(x32->exit_code == 0);
  const auto policy = cms::generate::sandbox_seccomp_policy(false, false);
  CHECK(policy.find("POLICY cms_generator") != std::string::npos);
  CHECK(policy.find("USE cms_generator DEFAULT ALLOW") != std::string::npos);
  CHECK(policy.find("unlink") != std::string::npos);
  CHECK(policy.find("io_uring_setup") != std::string::npos);
  CHECK(policy.find("setsid") != std::string::npos);
  CHECK(policy.find("socket") != std::string::npos);
}

TEST_CASE("the nsjail path is handed the equivalent seccomp policy", "[sandbox]") {
  const auto scratch = cms::testing::scratch_directory("generator-sandbox-nsjail");
  std::filesystem::create_directories(scratch);
  const auto args_file = scratch / "args.txt";
  const auto seccomp_file = scratch / "seccomp.txt";
  const auto fake = scratch / "fake-nsjail";
  std::ofstream{fake} << "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\0' \"$a\"; done > '"
                      << args_file.string() << "'\nwhile IFS= read -r line; do case \"$line\" in "
                      << "Seccomp:*) printf '%s\\n' \"$line\" > '" << seccomp_file.string()
                      << "';; esac; done < /proc/self/status\nexit 0\n";
  std::filesystem::permissions(fake, std::filesystem::perms::owner_all);
  auto limits = cms::generate::default_sandbox_limits();
  limits.nsjail_path = fake;
  limits.require_nsjail = true;
  const auto outcome = cms::generate::run_sandboxed(
      {"/bin/sh", "-c", "exit 0"}, limits,
      cms::generate::SandboxIo{.working_directory = scratch});
  REQUIRE(outcome.has_value());
  CHECK_FALSE(outcome->is_signaled);
  CHECK(outcome->exit_code == 0);
  auto stream = std::ifstream{args_file};
  const auto raw = std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  auto args = std::vector<std::string>{};
  auto start = std::size_t{0};
  while (start < raw.size()) {
    const auto end = raw.find('\0', start);
    args.push_back(raw.substr(start, end == std::string::npos ? std::string::npos : end - start));
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  CHECK(std::find(args.begin(), args.end(), "--clone_newnet") != args.end());
  CHECK(std::find(args.begin(), args.end(), "--bindmount") == args.end());
  const auto ro_bind = std::find(args.begin(), args.end(), "--bindmount_ro");
  REQUIRE(ro_bind != args.end());
  REQUIRE(ro_bind + 1 != args.end());
  CHECK(*(ro_bind + 1) == scratch.string());
  const auto seccomp_arg = std::find(args.begin(), args.end(), "--seccomp_string");
  REQUIRE(seccomp_arg != args.end());
  REQUIRE(seccomp_arg + 1 != args.end());
  CHECK(*(seccomp_arg + 1) == cms::generate::sandbox_seccomp_policy(false, false));
  auto seccomp_stream = std::ifstream{seccomp_file};
  const auto status = std::string{std::istreambuf_iterator<char>{seccomp_stream},
                                  std::istreambuf_iterator<char>{}};
  CHECK(status.find("Seccomp:\t2") != std::string::npos);
}

TEST_CASE("nsjail receives the rlimits in MiB and the baseline PATH", "[sandbox]") {
  const auto scratch = cms::testing::scratch_directory("generator-sandbox-rlimits");
  std::filesystem::create_directories(scratch);
  const auto args_file = scratch / "args.txt";
  const auto fake = scratch / "fake-nsjail";
  std::ofstream{fake} << "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\0' \"$a\"; done > '"
                      << args_file.string() << "'\nexit 0\n";
  std::filesystem::permissions(fake, std::filesystem::perms::owner_all);
  const auto read_arguments = [&args_file]() -> std::vector<std::string> {
    auto stream = std::ifstream{args_file};
    const auto raw =
        std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    auto args = std::vector<std::string>{};
    auto start = std::size_t{0};
    while (start < raw.size()) {
      const auto end = raw.find('\0', start);
      args.push_back(raw.substr(start, end == std::string::npos ? std::string::npos : end - start));
      if (end == std::string::npos) {
        break;
      }
      start = end + 1;
    }
    return args;
  };
  const auto after = [](const std::vector<std::string>& args, std::string_view flag) -> std::string {
    const auto found = std::find(args.begin(), args.end(), flag);
    return found == args.end() || found + 1 == args.end() ? std::string{} : *(found + 1);
  };
  const auto capture = [&](cms::generate::SandboxLimits limits) -> std::vector<std::string> {
    std::filesystem::remove(args_file);
    limits.nsjail_path = fake;
    limits.require_nsjail = true;
    const auto outcome = cms::generate::run_sandboxed(
        {"/bin/sh", "-c", "exit 0"}, limits,
        cms::generate::SandboxIo{.working_directory = scratch});
    REQUIRE(outcome.has_value());
    return read_arguments();
  };

  const auto defaults = cms::generate::default_sandbox_limits();
  const auto default_args = capture(defaults);
  CHECK(after(default_args, "--rlimit_as") == "1024");
  CHECK(after(default_args, "--rlimit_fsize") == "64");
  CHECK(after(default_args, "--rlimit_nproc") == "64");
  CHECK(after(default_args, "--rlimit_nofile") == "64");
  CHECK(after(default_args, "--env") == "PATH=/usr/local/bin:/usr/bin:/bin");

  auto tool = defaults;
  tool.enforce_process_limit = false;
  const auto tool_args = capture(tool);
  CHECK(after(tool_args, "--rlimit_nproc").empty());

  // The raw bytes are also the RLIMIT_AS/RLIMIT_FSIZE of the nsjail launcher, so the small probe keeps
  // enough address space and file size for the fake nsjail to start and record its arguments.
  auto small = defaults;
  small.address_space_bytes = 32ULL * 1024ULL * 1024ULL + 1;
  small.file_size_bytes = 4ULL * 1024ULL * 1024ULL + 1;
  const auto small_args = capture(small);
  CHECK(after(small_args, "--rlimit_as") == "33");
  CHECK(after(small_args, "--rlimit_fsize") == "5");

  auto large = defaults;
  large.address_space_bytes = 8ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL;
  large.file_size_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
  const auto large_args = capture(large);
  CHECK(after(large_args, "--rlimit_as") == "8388608");
  CHECK(after(large_args, "--rlimit_fsize") == "2048");

  auto address_overflow = defaults;
  address_overflow.address_space_bytes = std::numeric_limits<std::uint64_t>::max();
  address_overflow.nsjail_path = fake;
  address_overflow.require_nsjail = true;
  std::filesystem::remove(args_file);
  const auto refused_address = cms::generate::run_sandboxed(
      {"/bin/sh", "-c", "exit 0"}, address_overflow,
      cms::generate::SandboxIo{.working_directory = scratch});
  REQUIRE(!refused_address.has_value());
  CHECK(refused_address.error().code == cms::ErrorCode::invalid_argument);
  CHECK_FALSE(std::filesystem::exists(args_file));

  auto file_overflow = defaults;
  file_overflow.file_size_bytes = std::numeric_limits<std::uint64_t>::max();
  file_overflow.nsjail_path = fake;
  file_overflow.require_nsjail = true;
  const auto refused_file = cms::generate::run_sandboxed(
      {"/bin/sh", "-c", "exit 0"}, file_overflow,
      cms::generate::SandboxIo{.working_directory = scratch});
  REQUIRE(!refused_file.has_value());
  CHECK(refused_file.error().code == cms::ErrorCode::invalid_argument);
  CHECK_FALSE(std::filesystem::exists(args_file));
}

TEST_CASE("a non-native architecture value is killed by the ABI guard pattern", "[sandbox]") {
#if defined(__x86_64__)
  constexpr std::uint32_t WRONG_ARCH = AUDIT_ARCH_AARCH64;
#elif defined(__aarch64__)
  constexpr std::uint32_t WRONG_ARCH = AUDIT_ARCH_X86_64;
#else
  constexpr std::uint32_t WRONG_ARCH = AUDIT_ARCH_AARCH64;
#endif
  const auto child = ::fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    const auto filter = std::array<sock_filter, 4>{
        sock_filter{.code = BPF_LD | BPF_W | BPF_ABS,
                    .jt = 0,
                    .jf = 0,
                    .k = static_cast<std::uint32_t>(offsetof(seccomp_data, arch))},
        sock_filter{.code = BPF_JMP | BPF_JEQ | BPF_K, .jt = 1, .jf = 0, .k = WRONG_ARCH},
        sock_filter{.code = BPF_RET | BPF_K, .jt = 0, .jf = 0, .k = SECCOMP_RET_KILL_PROCESS},
        sock_filter{.code = BPF_RET | BPF_K, .jt = 0, .jf = 0, .k = SECCOMP_RET_ALLOW}};
    const auto program = sock_fprog{.len = static_cast<unsigned short>(filter.size()),
                                    .filter = const_cast<sock_filter*>(filter.data())};
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
        ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
      ::_exit(2);
    }
    ::_exit(0);
  }
  auto status = 0;
  REQUIRE(::waitpid(child, &status, 0) == child);
  CHECK(WIFSIGNALED(status));
  CHECK(WTERMSIG(status) == SIGSYS);
}
