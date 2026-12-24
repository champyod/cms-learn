#include <cms/generate/process_supervisor.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <poll.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace cms::generate {
namespace {

auto open_process_descriptor(pid_t child) -> int {
#if defined(SYS_pidfd_open)
  return static_cast<int>(::syscall(SYS_pidfd_open, child, 0));
#else
  (void)child;
  return -1;
#endif
}

auto to_arguments(const std::vector<std::string>& values) -> std::vector<char*> {
  auto pointers = std::vector<char*>{};
  pointers.reserve(values.size() + 1);
  for (const auto& value : values) {
    pointers.push_back(const_cast<char*>(value.c_str()));
  }
  pointers.push_back(nullptr);
  return pointers;
}

auto resolve_program(std::string_view program) -> std::string {
  if (program.find('/') != std::string_view::npos) {
    return std::string{program};
  }
  const auto* path = std::getenv("PATH");
  const auto search = path == nullptr ? std::string{"/usr/local/bin:/usr/bin:/bin"} : std::string{path};
  auto start = std::size_t{0};
  while (start <= search.size()) {
    const auto colon = search.find(':', start);
    const auto piece = search.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
    if (!piece.empty()) {
      const auto candidate = piece + "/" + std::string{program};
      if (::access(candidate.c_str(), X_OK) == 0) {
        return candidate;
      }
    }
    if (colon == std::string::npos) {
      break;
    }
    start = colon + 1;
  }
  return std::string{program};
}

auto wait_status_result(int status) -> ChildResult {
  if (WIFSIGNALED(status)) {
    return ChildResult{.is_signaled = true, .exit_code = 0, .signal = WTERMSIG(status)};
  }
  return ChildResult{.is_signaled = false, .exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                     .signal = 0};
}

}  // namespace

ChildProcess::ChildProcess(ChildProcess&& other) noexcept
    : pid_(std::exchange(other.pid_, -1)),
      descriptor_(std::exchange(other.descriptor_, -1)),
      result_(std::move(other.result_)) {}

auto ChildProcess::operator=(ChildProcess&& other) noexcept -> ChildProcess& {
  if (this == &other) {
    return *this;
  }
  if (is_started() && !result_.has_value()) {
    (void)send_group(SIGKILL);
    (void)wait_blocking();
  }
  if (descriptor_ >= 0) {
    ::close(descriptor_);
  }
  pid_ = std::exchange(other.pid_, -1);
  descriptor_ = std::exchange(other.descriptor_, -1);
  result_ = std::move(other.result_);
  return *this;
}

ChildProcess::~ChildProcess() {
  if (descriptor_ >= 0) {
    ::close(descriptor_);
  }
  if (pid_ <= 0 || result_.has_value()) {
    return;
  }
  (void)::kill(-pid_, SIGKILL);
  auto status = 0;
  while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
  }
}

auto ChildProcess::spawn(const std::vector<std::string>& arguments) -> Result<ChildProcess> {
  if (arguments.empty() || arguments.front().empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "a generation child needs an executable to run"));
  }
  auto handshake = std::array<int, 2>{-1, -1};
  if (::pipe2(handshake.data(), O_CLOEXEC) != 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the generation child readiness pipe could not be created: " +
                                           std::string{std::strerror(errno)}));
  }
  auto program = resolve_program(arguments.front());
  auto argv = to_arguments(arguments);
  argv[0] = program.data();
  auto nofile = rlimit{};
  (void)::getrlimit(RLIMIT_NOFILE, &nofile);
  const auto max_fds = static_cast<int>(std::min<std::uint64_t>(nofile.rlim_cur, 4096));
  const auto parent = ::getpid();
  const auto child = ::fork();
  if (child < 0) {
    ::close(handshake[0]);
    ::close(handshake[1]);
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the generation child could not be forked: " +
                                           std::string{std::strerror(errno)}));
  }
  if (child == 0) {
    ::close(handshake[0]);
    struct sigaction action {};
    action.sa_handler = SIG_DFL;
    (void)::sigaction(SIGTERM, &action, nullptr);
    (void)::sigaction(SIGINT, &action, nullptr);
    const auto fail = [&handshake]() {
      const auto byte = char{'F'};
      const auto written = ::write(handshake[1], &byte, 1);
      (void)written;
      ::_exit(127);
    };
    if (::setpgid(0, 0) != 0 || ::prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 ||
        ::getppid() != parent) {
      fail();
    }
    for (auto fd = 3; fd < max_fds; ++fd) {
      if (fd != handshake[1]) {
        ::close(fd);
      }
    }
    ::execve(argv[0], argv.data(), environ);
    fail();
  }
  ::close(handshake[1]);
  auto readiness = char{0};
  auto bytes = ssize_t{0};
  do {
    bytes = ::read(handshake[0], &readiness, 1);
  } while (bytes < 0 && errno == EINTR);
  ::close(handshake[0]);
  if (bytes > 0) {
    (void)::kill(-child, SIGKILL);
    auto status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the generation child failed before exec"));
  }
  // The child sets its own process group before exec; doing it in the parent too closes the window in which a
  // cancel could arrive before the child ran.
  (void)::setpgid(child, child);
  auto process = ChildProcess{};
  process.pid_ = child;
  process.descriptor_ = open_process_descriptor(child);
  return process;
}

auto ChildProcess::reap_now() -> Result<std::optional<ChildResult>> {
  if (result_.has_value()) {
    return std::optional<ChildResult>{*result_};
  }
  auto info = siginfo_t{};
  const auto observed = ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT);
  if (observed == 0 && info.si_pid == 0) {
    return std::optional<ChildResult>{};
  }
  if (observed < 0 && errno == EINTR) {
    return std::optional<ChildResult>{};
  }
  if (observed < 0) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the generation child could not be observed: " +
                                           std::string{std::strerror(errno)}));
  }
  (void)::kill(-pid_, SIGKILL);
  auto status = 0;
  const auto seen = ::waitpid(pid_, &status, 0);
  if (seen < 0) {
    if (errno == EINTR) {
      return reap_now();
    }
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "the generation child could not be reaped: " +
                                           std::string{std::strerror(errno)}));
  }
  result_ = wait_status_result(status);
  if (descriptor_ >= 0) {
    ::close(descriptor_);
    descriptor_ = -1;
  }
  return std::optional<ChildResult>{*result_};
}

auto ChildProcess::wait_for(std::chrono::milliseconds timeout)
    -> Result<std::optional<ChildResult>> {
  if (!is_started()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "no generation child is running"));
  }
  if (const auto immediate = reap_now(); !immediate) {
    return std::unexpected(immediate.error());
  } else if (immediate->has_value()) {
    return immediate;
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (true) {
    const auto remaining = deadline - std::chrono::steady_clock::now();
    if (remaining <= std::chrono::steady_clock::duration::zero()) {
      return std::optional<ChildResult>{};
    }
    if (descriptor_ >= 0) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
      const auto timeout_ms = static_cast<int>(
          std::min(left, static_cast<std::int64_t>(std::numeric_limits<int>::max())));
      auto watch = ::pollfd{.fd = descriptor_, .events = POLLIN, .revents = 0};
      const auto ready = ::poll(&watch, 1, timeout_ms);
      if (ready < 0 && errno != EINTR) {
        return std::unexpected(Error::make(ErrorCode::unavailable,
                                           "the generation child could not be watched: " +
                                               std::string{std::strerror(errno)}));
      }
    } else {
      const auto slice = std::min(std::chrono::duration_cast<std::chrono::milliseconds>(remaining),
                                  std::chrono::milliseconds{10});
      std::this_thread::sleep_for(slice);
    }
    if (const auto reaped = reap_now(); !reaped) {
      return std::unexpected(reaped.error());
    } else if (reaped->has_value()) {
      return reaped;
    }
  }
}

auto ChildProcess::wait_blocking() -> Result<ChildResult> {
  if (!is_started()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "no generation child is running"));
  }
  if (result_.has_value()) {
    return *result_;
  }
  auto info = siginfo_t{};
  while (::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOWAIT) < 0) {
    if (errno != EINTR) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the generation child could not be observed: " +
                                             std::string{std::strerror(errno)}));
    }
  }
  (void)::kill(-pid_, SIGKILL);
  auto status = 0;
  while (::waitpid(pid_, &status, 0) < 0) {
    if (errno != EINTR) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "the generation child could not be reaped: " +
                                             std::string{std::strerror(errno)}));
    }
  }
  result_ = wait_status_result(status);
  if (descriptor_ >= 0) {
    ::close(descriptor_);
    descriptor_ = -1;
  }
  return *result_;
}

auto ChildProcess::send_group(int signal_number) -> bool {
  if (!is_started()) {
    return false;
  }
  return ::kill(-pid_, signal_number) == 0;
}

auto ChildProcess::terminate(std::chrono::milliseconds grace) -> Result<ChildResult> {
  if (!is_started()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "no generation child is running"));
  }
  if (result_.has_value()) {
    return *result_;
  }
  (void)send_group(SIGTERM);
  if (const auto waited = wait_for(grace); !waited) {
    return std::unexpected(waited.error());
  } else if (waited->has_value()) {
    return **waited;
  }
  (void)send_group(SIGKILL);
  return wait_blocking();
}

}  // namespace cms::generate
