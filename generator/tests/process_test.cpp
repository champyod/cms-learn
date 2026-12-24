#include <cms/generate/process_supervisor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cms/testing/scratch_directory.hpp>

namespace {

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

auto wait_until_gone(pid_t pid, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (process_is_gone(pid)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return process_is_gone(pid);
}

auto read_pid_file(const std::filesystem::path& path, std::chrono::milliseconds timeout) -> pid_t {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto stream = std::ifstream{path};
    auto pid = std::int64_t{-1};
    if (stream >> pid && pid > 0) {
      return static_cast<pid_t>(pid);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return -1;
}

}  // namespace

TEST_CASE("a generation child exits with its own status and is reaped", "[daemon]") {
  auto child = cms::generate::ChildProcess::spawn({"/bin/sh", "-c", "exit 3"});
  REQUIRE(child.has_value());

  const auto result = child->wait_blocking();

  REQUIRE(result.has_value());
  CHECK_FALSE(result->is_signaled);
  CHECK(result->exit_code == 3);
  CHECK(::waitpid(child->pid(), nullptr, WNOHANG) < 0);
}

TEST_CASE("terminate sends SIGTERM to the process group and escalates to SIGKILL after the grace", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-process-ignore-term");
  std::filesystem::create_directories(scratch);
  const auto ready = scratch / "ready";
  auto child = cms::generate::ChildProcess::spawn({"/bin/sh", "-c",
                                                   "trap '' TERM; echo ready > '" + ready.string() +
                                                       "'; sleep 30"});
  REQUIRE(child.has_value());
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{2000};
  while (!std::filesystem::exists(ready) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  REQUIRE(std::filesystem::exists(ready));

  const auto result = child->terminate(std::chrono::milliseconds{150});

  REQUIRE(result.has_value());
  CHECK(result->is_signaled);
  CHECK(result->signal == SIGKILL);
}

TEST_CASE("a child and every process it forks share the child's process group", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-process-group");
  std::filesystem::create_directories(scratch);
  const auto pid_file = scratch / "grandchild.pid";
  const auto command = "sleep 30 & echo $! > '" + pid_file.string() + "'; wait";
  auto child = cms::generate::ChildProcess::spawn({"/bin/sh", "-c", command});
  REQUIRE(child.has_value());
  const auto grandchild = read_pid_file(pid_file, std::chrono::milliseconds{2000});
  REQUIRE(grandchild > 0);
  CHECK(::getpgid(grandchild) == child->pid());

  const auto result = child->terminate(std::chrono::milliseconds{100});
  REQUIRE(result.has_value());
  CHECK(result->is_signaled);

  CHECK(wait_until_gone(grandchild, std::chrono::milliseconds{2000}));
}

TEST_CASE("a child receives SIGTERM when its parent process dies", "[daemon]") {
  auto ends = std::array<int, 2>{-1, -1};
  REQUIRE(::pipe(ends.data()) == 0);
  const auto middle = ::fork();
  REQUIRE(middle >= 0);
  if (middle == 0) {
    ::close(ends[0]);
    auto child = cms::generate::ChildProcess::spawn({"/bin/sh", "-c", "sleep 30"});
    if (!child) {
      ::_exit(2);
    }
    const auto grandchild = child->pid();
    const auto written = ::write(ends[1], &grandchild, sizeof(grandchild));
    if (written != static_cast<ssize_t>(sizeof(grandchild))) {
      ::_exit(3);
    }
    ::close(ends[1]);
    ::pause();
    ::_exit(0);
  }
  ::close(ends[1]);
  auto grandchild = pid_t{-1};
  const auto read = ::read(ends[0], &grandchild, sizeof(grandchild));
  ::close(ends[0]);
  REQUIRE(read == static_cast<ssize_t>(sizeof(grandchild)));
  REQUIRE(grandchild > 0);
  CHECK_FALSE(process_is_gone(grandchild));

  REQUIRE(::kill(middle, SIGKILL) == 0);
  auto status = 0;
  REQUIRE(::waitpid(middle, &status, 0) == middle);

  CHECK(wait_until_gone(grandchild, std::chrono::milliseconds{2000}));
}
