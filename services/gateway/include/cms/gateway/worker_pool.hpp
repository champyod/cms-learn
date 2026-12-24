#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace cms::gateway {

/// @brief Per-task cancellation token whose hooks are invoked when the pool stops.
class CancelToken {
 public:
  using Hook = std::function<void()>;

  /// @brief Registers a hook; an already-cancelled token runs the hook immediately.
  [[nodiscard]] std::uint64_t add_hook(Hook hook);

  /// @brief Removes a hook previously returned by add_hook.
  void remove_hook(std::uint64_t id);

  /// @brief Marks the token cancelled and runs every registered hook once.
  void cancel();

  /// @brief Whether cancel() has run.
  [[nodiscard]] bool is_cancelled() const;

 private:
  mutable std::mutex mutex_;
  bool cancelled_{false};
  std::uint64_t next_id_{1};
  std::map<std::uint64_t, Hook> hooks_;
};

/// @brief Cancellation token shared by the worker task running on the current thread.
[[nodiscard]] std::shared_ptr<CancelToken> current_cancel_token() noexcept;

/// @brief Fixed-size thread pool that runs blocking work off the HTTP event loop.
class WorkerPool {
 public:
  /// @brief Starts @p workers threads after validating the thread count.
  explicit WorkerPool(
      std::size_t workers,
      std::chrono::milliseconds shutdown_grace = std::chrono::milliseconds(250));
  ~WorkerPool();
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;

  /// @brief Queues one callable and its optional cancellation token; dropped once stopped.
  void submit(std::function<void()> task, std::shared_ptr<CancelToken> token = nullptr);

  /// @brief Stops accepting work, cancels in-flight tokens, drops queued tasks, bounds join.
  void stop();

  /// @brief Number of worker threads.
  [[nodiscard]] std::size_t size() const { return size_; }

  /// @brief Whether stop() has begun.
  [[nodiscard]] bool stopping() const;

 private:
  struct State;
  static void run(std::shared_ptr<State> state);

  std::shared_ptr<State> state_;
  std::size_t size_{0};
  std::chrono::milliseconds shutdown_grace_;
  std::vector<std::thread> threads_;
};

}  // namespace cms::gateway
