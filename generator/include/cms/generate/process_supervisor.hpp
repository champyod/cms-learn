#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include <sys/types.h>

#include <cms/error.hpp>

namespace cms::generate {

inline constexpr std::chrono::milliseconds DEFAULT_CANCEL_GRACE{10000};

/// @brief How one generation child ended.
struct ChildResult {
  bool is_signaled{false};
  int exit_code{0};
  int signal{0};
};

/// @brief One fresh fork/exec generation child in its own process group.
class ChildProcess {
 public:
  ChildProcess() = default;
  ChildProcess(ChildProcess&& other) noexcept;
  auto operator=(ChildProcess&& other) noexcept -> ChildProcess&;
  ChildProcess(const ChildProcess&) = delete;
  auto operator=(const ChildProcess&) -> ChildProcess& = delete;
  ~ChildProcess();

  /// @brief Forks and execs @p arguments in a fresh process group with parent-death SIGTERM.
  [[nodiscard]] static auto spawn(const std::vector<std::string>& arguments) -> Result<ChildProcess>;

  [[nodiscard]] auto is_started() const -> bool { return pid_ > 0; }
  [[nodiscard]] auto pid() const -> pid_t { return pid_; }

  /// @return The child's result when it exited within @p timeout, nothing on timeout, or a wait error.
  [[nodiscard]] auto wait_for(std::chrono::milliseconds timeout)
      -> Result<std::optional<ChildResult>>;

  /// @return The child's result after waiting for it to exit.
  [[nodiscard]] auto wait_blocking() -> Result<ChildResult>;

  /// @brief Sends @p signal_number to every process in the child's process group.
  auto send_group(int signal_number) -> bool;

  /// @brief Sends SIGTERM to the group, waits @p grace, escalates to SIGKILL, and reaps the child.
  [[nodiscard]] auto terminate(std::chrono::milliseconds grace) -> Result<ChildResult>;

  [[nodiscard]] auto result() const -> const std::optional<ChildResult>& { return result_; }

 private:
  pid_t pid_{-1};
  int descriptor_{-1};
  std::optional<ChildResult> result_{};

  [[nodiscard]] auto reap_now() -> Result<std::optional<ChildResult>>;
};

}  // namespace cms::generate
