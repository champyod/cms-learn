#include <cms/generate/specification.hpp>
#include <cms/generate/executor.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <charconv>
#include <unistd.h>

#include <cms/generate/sandbox.hpp>

namespace cms::generate {
namespace {

constexpr std::string_view COMPILER = "c++";
constexpr std::string_view SOURCE = "main.cpp";
constexpr std::string_view PROGRAM = "oracle";
constexpr std::string_view CASE_IN = "case.in";
constexpr std::string_view CASE_OUT = "case.out";
constexpr std::string_view COMPILE_ERROR = "compile.err";
constexpr std::string_view MEASURE_GUARD = "measure_guard.cpp";
constexpr std::string_view PEAK_FILE = "peak.txt";
constexpr int COMPILE_WALL_SECONDS = 120;
constexpr std::int64_t FLOOR_WALL_SECONDS = 30;
constexpr std::int64_t GRACE_SECONDS = 2;
constexpr std::int64_t MILLISECONDS_PER_SECOND = 1000;
/// How often the parent samples the child's own high-water mark while it runs. Small enough that a program of a few
/// milliseconds is sampled many times, large enough that a ten-second one does not spend the parent's time on it.
constexpr long POLL_NANOSECONDS = 100'000;

/// Linked into the measured program so the process reports its own high-water marks at exit: a run shorter than the
/// sampler's first turn finishes before the status file is read, and both marks vanish with the process, so the
/// parent's sampler alone could report a fast program's footprint as unreadable. The sampler stays as the fallback
/// for a program that leaves through _exit or a signal and never runs the destructor.
constexpr std::string_view MEASURE_GUARD_SOURCE = R"(#include <cstdio>
#include <unistd.h>
namespace {
__attribute__((destructor)) void cms_report_peaks() {
  auto status = std::fopen("/proc/self/status", "r");
  if (status == nullptr) {
    return;
  }
  long long hwm = 0;
  long long peak = 0;
  char line[256];
  while (std::fgets(line, sizeof line, status) != nullptr) {
    if (std::sscanf(line, "VmHWM: %lld", &hwm) != 1) {
      std::sscanf(line, "VmPeak: %lld", &peak);
    }
  }
  std::fclose(status);
  if (hwm <= 0 || peak <= 0) {
    return;
  }
  const auto written = ::dprintf(3, "%lld %lld\n", hwm, peak);
  (void)written;
}
}
)";

auto read_text(const std::filesystem::path& path) -> std::string {
  auto stream = std::ifstream{path, std::ios::binary};
  auto buffer = std::ostringstream{};
  buffer << stream.rdbuf();
  return buffer.str();
}

auto write_text(const std::filesystem::path& path, std::string_view text) -> bool {
  auto stream = std::ofstream{path, std::ios::trunc | std::ios::binary};
  stream << text;
  return static_cast<bool>(stream);
}

auto first_line(std::string_view text) -> std::string {
  const auto end = text.find('\n');
  const auto line = text.substr(0, end == std::string_view::npos ? text.size() : end);
  return std::string{line};
}

/// @return @p key's value in `/proc/<pid>/status` in kB, or 0 when it cannot be read.
///
/// The two marks this reads are `VmHWM` (peak resident, what the program touched) and `VmPeak` (peak virtual, the
/// address space it mapped). Both belong to the address space that exists now, and `execve` replaces that space —
/// so a mark read after the program replaced the fork's copy is the program's own, never the pages it inherited.
/// Both only rise, so the largest sample taken while the program runs is its peak.
auto status_kb(pid_t pid, std::string_view key) -> std::int64_t {
  auto stream = std::ifstream{"/proc/" + std::to_string(pid) + "/status"};
  auto line = std::string{};
  while (std::getline(stream, line)) {
    if (line.rfind(key, 0) != 0) {
      continue;
    }
    auto value = std::int64_t{0};
    const auto digits = std::string_view{line}.substr(key.size());
    const auto first = digits.find_first_of("0123456789");
    if (first == std::string_view::npos) {
      return 0;
    }
    const auto end = digits.find_first_not_of("0123456789", first);
    const auto parsed = std::from_chars(digits.data() + first, digits.data() + (end == std::string_view::npos ? digits.size() : end), value);
    return parsed.ec == std::errc{} ? value : 0;
  }
  return 0;
}

auto peak_resident_kb(pid_t pid) -> std::int64_t { return status_kb(pid, "VmHWM:"); }

auto peak_reserved_kb(pid_t pid) -> std::int64_t { return status_kb(pid, "VmPeak:"); }

/// @return Whether @p pid already runs @p program, so a sample taken before `execve` — when the child still holds the
/// parent's pages — is never mistaken for the program's own footprint.
auto is_running(pid_t pid, std::string_view program) -> bool {
  const auto link = "/proc/" + std::to_string(pid) + "/exe";
  auto target = std::array<char, 4096>{};
  const auto length = readlink(link.c_str(), target.data(), target.size() - 1);
  if (length <= 0) {
    return false;
  }
  const auto path = std::string_view{target.data(), static_cast<std::size_t>(length)};
  return path.size() > program.size() &&
         path.compare(path.size() - program.size(), program.size(), program) == 0 &&
         path[path.size() - program.size() - 1] == '/';
}

/// @return The exit status, or -1 when the child could not be started or did not return in time.
///
/// When @p measurement is named the parent samples the child's own high-water mark while it runs. `wait4`'s
/// `ru_maxrss` cannot answer: it is the peak of the whole process, including the pages the fork inherits from its
/// parent — a sanitizer-built test binary is ~140 MB resident — so a three-megabyte program measured that way reports
/// its parent's size, and ADR 0048's half-limit margin contradicts itself for any small task.
auto run_child(const std::vector<std::string>& arguments, const std::filesystem::path& directory,
               const std::filesystem::path& input, const std::filesystem::path& output,
               int wall_seconds, ProgramMeasurement* measurement, std::string_view program = {}) -> int {
  const auto is_compile = program.empty();
  auto limits = default_sandbox_limits();
  limits.wall_timeout = std::chrono::seconds{wall_seconds};
  limits.allow_file_writes = is_compile;
  limits.enforce_process_limit = !is_compile;
  const auto io = SandboxIo{.working_directory = directory,
                            .stdin_path = input,
                            .stdout_path = output,
                            .stderr_path = is_compile ? output : std::filesystem::path{},
                            .extra_output_path = measurement == nullptr
                                                     ? std::filesystem::path{}
                                                     : std::filesystem::path{directory / PEAK_FILE}};
  auto running = std::atomic<bool>{false};
  auto sampler = std::thread{};
  const auto on_started = [&](pid_t child) {
    if (measurement == nullptr) {
      return;
    }
    running.store(true);
    sampler = std::thread([&, child]() {
      const auto interval = timespec{.tv_sec = 0, .tv_nsec = POLL_NANOSECONDS};
      while (running.load()) {
        if (is_running(child, program)) {
          const auto peak = peak_resident_kb(child);
          if (peak > measurement->peak_memory_kb) {
            measurement->peak_memory_kb = peak;
          }
          const auto reserved = peak_reserved_kb(child);
          if (reserved > measurement->peak_reserved_kb) {
            measurement->peak_reserved_kb = reserved;
          }
        }
        nanosleep(&interval, nullptr);
      }
    });
  };
  const auto outcome = run_sandboxed(arguments, limits, io, on_started);
  running.store(false);
  if (sampler.joinable()) {
    sampler.join();
  }
  if (!outcome || outcome->is_timed_out || outcome->is_signaled) {
    return -1;
  }
  return outcome->exit_code;
}

auto scratch_directory() -> std::filesystem::path {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("cms-oracle-" + std::to_string(static_cast<long>(getpid())) + "-" + std::to_string(now));
}

/// @return What @p source answered for @p input, and in @p measurement what the run itself cost when it is named.
auto run_program_measured(std::string_view source, std::string_view input, std::int64_t time_limit_ms,
                          ProgramMeasurement* measurement) -> Result<std::string> {
  if (source.find("int main") == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the program is not a complete program: it has no int main"));
  }
  const auto directory = scratch_directory();
  struct Cleanup {
    const std::filesystem::path& path;
    ~Cleanup() {
      auto ignored = std::error_code{};
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup_guard{directory};
  auto cleanup = std::error_code{};
  std::filesystem::create_directories(directory, cleanup);
  if (cleanup) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "no scratch directory for the program: " + cleanup.message()));
  }
  if (!write_text(directory / SOURCE, source) || !write_text(directory / CASE_IN, input)) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "the program's scratch files could not be written"));
  }
  if (measurement != nullptr && !write_text(directory / MEASURE_GUARD, MEASURE_GUARD_SOURCE)) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "the measurement guard could not be written"));
  }
  auto compile_arguments = std::vector<std::string>{std::string{COMPILER}, "-std=c++17", "-O2", "-pipe", "-o",
                                                    std::string{PROGRAM}, std::string{SOURCE}};
  if (measurement != nullptr) {
    compile_arguments.push_back(std::string{MEASURE_GUARD});
  }
  const auto compile = run_child(compile_arguments, directory, "/dev/null", directory / COMPILE_ERROR,
                                 COMPILE_WALL_SECONDS, nullptr);
  if (compile != 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "does not compile: " + first_line(read_text(directory / COMPILE_ERROR))));
  }
  (void)::chmod((directory / PROGRAM).c_str(), 0755);
  const auto wall = std::max<std::int64_t>(FLOOR_WALL_SECONDS,
                                           time_limit_ms / MILLISECONDS_PER_SECOND + GRACE_SECONDS);
  auto measurement_value = ProgramMeasurement{};
  const auto started = std::chrono::steady_clock::now();
  const auto ran = run_child({"./" + std::string{PROGRAM}}, directory, directory / CASE_IN,
                             directory / CASE_OUT, static_cast<int>(wall),
                             measurement == nullptr ? nullptr : &measurement_value, PROGRAM);
  const auto finished = std::chrono::steady_clock::now();
  if (ran != 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "did not finish the case within " + std::to_string(wall) + " s (exit " +
                                           std::to_string(ran) + ")"));
  }
  if (measurement != nullptr) {
    measurement->time_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(finished - started).count();
    auto peak_memory_kb = measurement_value.peak_memory_kb;
    auto peak_reserved_kb = measurement_value.peak_reserved_kb;
    const auto reported = read_text(directory / PEAK_FILE);
    auto stream = std::istringstream{reported};
    auto reported_memory_kb = std::int64_t{0};
    auto reported_reserved_kb = std::int64_t{0};
    if (stream >> reported_memory_kb >> reported_reserved_kb && reported_memory_kb > 0 &&
        reported_reserved_kb > 0) {
      peak_memory_kb = reported_memory_kb;
      peak_reserved_kb = reported_reserved_kb;
    }
    if (peak_memory_kb == 0 || peak_reserved_kb == 0) {
      return std::unexpected(Error::make(
          ErrorCode::unavailable,
          "answered the case but its peak used and reserved memory could not both be read from /proc/<pid>/status, "
          "so the limits it has to fit cannot be measured"));
    }
    measurement->peak_memory_kb = peak_memory_kb;
    measurement->peak_reserved_kb = peak_reserved_kb;
  }
  auto answer = read_text(directory / CASE_OUT);
  if (answer.find_first_not_of(" \t\r\n") == std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "answered the case with nothing"));
  }
  return answer;
}

}  // namespace

auto run_program(std::string_view source, std::string_view input, std::int64_t time_limit_ms)
    -> Result<std::string> {
  if (auto backend = active_program_backend(); backend != nullptr) {
    return backend->run_program(source, input, time_limit_ms);
  }
  return run_program_measured(source, input, time_limit_ms, nullptr);
}

auto run_program_over(std::string_view source, const std::vector<std::string>& inputs,
                      std::int64_t time_limit_ms) -> Result<std::vector<ProgramRun>> {
  if (auto backend = active_program_backend(); backend != nullptr) {
    return backend->run_program_over(source, inputs, time_limit_ms);
  }
  if (source.find("int main") == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the program is not a complete program: it has no int main"));
  }
  const auto directory = scratch_directory();
  struct Cleanup {
    const std::filesystem::path& path;
    ~Cleanup() {
      auto ignored = std::error_code{};
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup_guard{directory};
  auto cleanup = std::error_code{};
  std::filesystem::create_directories(directory, cleanup);
  if (cleanup) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "no scratch directory for the program: " + cleanup.message()));
  }
  if (!write_text(directory / SOURCE, source)) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "the program's scratch file could not be written"));
  }
  const auto compile = run_child({std::string{COMPILER}, "-std=c++17", "-O2", "-pipe", "-o",
                                  std::string{PROGRAM}, std::string{SOURCE}},
                                 directory, "/dev/null", directory / COMPILE_ERROR, COMPILE_WALL_SECONDS, nullptr);
  if (compile != 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "does not compile: " + first_line(read_text(directory / COMPILE_ERROR))));
  }
  (void)::chmod((directory / PROGRAM).c_str(), 0755);
  const auto wall = std::max<std::int64_t>(FLOOR_WALL_SECONDS,
                                           time_limit_ms / MILLISECONDS_PER_SECOND + GRACE_SECONDS);
  auto runs = std::vector<ProgramRun>{};
  runs.reserve(inputs.size());
  for (const auto& input : inputs) {
    if (!write_text(directory / CASE_IN, input)) {
      return std::unexpected(Error::make(ErrorCode::unavailable, "the case could not be written"));
    }
    const auto code = run_child({"./" + std::string{PROGRAM}}, directory, directory / CASE_IN,
                                directory / CASE_OUT, static_cast<int>(wall), nullptr, PROGRAM);
    if (code != 0) {
      runs.push_back(ProgramRun{.is_ok = false, .output = {}});
      continue;
    }
    runs.push_back(ProgramRun{.is_ok = true, .output = read_text(directory / CASE_OUT)});
  }
  return runs;
}

/// @brief What a run cost: the wall time, and the peak used and reserved memory of the program itself.
///
/// The two memory numbers are the program's own, read from `/proc/<pid>/status:VmHWM` (touched pages) and `:VmPeak`
/// (mapped address space) while it runs. Both are high-water marks of the address space that exists at that moment,
/// and `execve` replaces that space, so the samples taken after the program has exec'd measure it alone. They are read
/// this way and not from `wait4`'s `ru_maxrss` because that mark covers the whole life of the process: the pages the
/// fork inherits from its parent count as its own until `execve` runs, and for a sanitizer-built test binary that is
/// ~140 MB, so a three-megabyte program measured that way reported its parent's size and ADR 0048's half-limit margin
/// could never pass for a small task.
auto measure_program(std::string_view source, std::string_view input, std::int64_t time_limit_ms)
    -> Result<ProgramMeasurement> {
  if (auto backend = active_program_backend(); backend != nullptr) {
    return backend->measure_program(source, input, time_limit_ms);
  }
  auto measurement = ProgramMeasurement{};
  const auto answer = run_program_measured(source, input, time_limit_ms, &measurement);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return measurement;
}

auto check_oracle(std::string_view source, std::string_view smallest_input, std::int64_t time_limit_ms)
    -> Result<OracleCheck> {
  if (auto backend = active_program_backend(); backend != nullptr) {
    return backend->check_oracle(source, smallest_input, time_limit_ms);
  }
  auto answer = run_program(source, smallest_input, time_limit_ms);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return OracleCheck{.smallest_input = std::string{smallest_input}, .answer = std::move(*answer)};
}

}  // namespace cms::generate
