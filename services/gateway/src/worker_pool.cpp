#include <cms/gateway/worker_pool.hpp>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace cms::gateway {
namespace {

thread_local std::shared_ptr<CancelToken> g_current_token;

}  // namespace

struct WorkerPool::State {
  struct Task {
    std::function<void()> run;
    std::shared_ptr<CancelToken> token;
  };

  std::mutex mutex;
  std::condition_variable cv;
  std::condition_variable idle_cv;
  std::deque<Task> queue;
  std::vector<std::shared_ptr<CancelToken>> active_tokens;
  std::size_t running_workers{0};
  bool stopped{false};
};

std::shared_ptr<CancelToken> current_cancel_token() noexcept { return g_current_token; }

std::uint64_t CancelToken::add_hook(Hook hook) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!cancelled_) {
      const std::uint64_t id = next_id_++;
      hooks_.emplace(id, std::move(hook));
      return id;
    }
  }
  if (hook) {
    hook();
  }
  return 0;
}

void CancelToken::remove_hook(std::uint64_t id) {
  std::lock_guard<std::mutex> lock(mutex_);
  hooks_.erase(id);
}

void CancelToken::cancel() {
  std::map<std::uint64_t, Hook> hooks;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancelled_) {
      return;
    }
    cancelled_ = true;
    hooks.swap(hooks_);
  }
  for (auto& [id, hook] : hooks) {
    static_cast<void>(id);
    if (hook) {
      hook();
    }
  }
}

bool CancelToken::is_cancelled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return cancelled_;
}

WorkerPool::WorkerPool(std::size_t workers, std::chrono::milliseconds shutdown_grace,
                       std::size_t queue_capacity)
    : state_(std::make_shared<State>()),
      size_(workers),
      queue_capacity_(queue_capacity),
      shutdown_grace_(shutdown_grace) {
  if (workers == 0 || workers > 256) {
    throw std::invalid_argument("worker pool size must be in [1, 256]");
  }
  if (queue_capacity == 0 || queue_capacity > 4096) {
    throw std::invalid_argument("worker pool queue capacity must be in [1, 4096]");
  }
  state_->running_workers = workers;
  threads_.reserve(workers);
  for (std::size_t index = 0; index < workers; ++index) {
    std::shared_ptr<State> state = state_;
    threads_.emplace_back([state]() mutable { run(std::move(state)); });
  }
}

WorkerPool::~WorkerPool() { stop(); }

bool WorkerPool::stopping() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->stopped;
}

bool WorkerPool::submit(std::function<void()> task, std::shared_ptr<CancelToken> token) {
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->stopped) {
      return false;
    }
    if (state_->queue.size() >= queue_capacity_) {
      return false;
    }
    state_->queue.push_back(State::Task{std::move(task), std::move(token)});
  }
  state_->cv.notify_one();
  return true;
}

std::size_t WorkerPool::queued_tasks() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->queue.size();
}

void WorkerPool::stop() {
  std::vector<std::shared_ptr<CancelToken>> tokens;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->stopped) {
      return;
    }
    state_->stopped = true;
    state_->queue.clear();
    tokens.swap(state_->active_tokens);
  }
  state_->cv.notify_all();
  for (const auto& token : tokens) {
    if (token) {
      token->cancel();
    }
  }
  {
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->idle_cv.wait_for(lock, shutdown_grace_,
                             [this]() { return state_->running_workers == 0; });
  }
  for (std::thread& thread : threads_) {
    if (thread.joinable()) {
      thread.detach();
    }
  }
  threads_.clear();
}

void WorkerPool::run(std::shared_ptr<State> state) {
  while (true) {
    State::Task task;
    {
      std::unique_lock<std::mutex> lock(state->mutex);
      state->cv.wait(lock, [&state]() { return state->stopped || !state->queue.empty(); });
      if (state->stopped) {
        break;
      }
      task = std::move(state->queue.front());
      state->queue.pop_front();
      if (task.token) {
        state->active_tokens.push_back(task.token);
      }
    }
    g_current_token = task.token;
    if (task.run) {
      task.run();
    }
    g_current_token.reset();
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (task.token) {
        const auto token = task.token;
        state->active_tokens.erase(
            std::remove(state->active_tokens.begin(), state->active_tokens.end(), token),
            state->active_tokens.end());
      }
    }
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->running_workers > 0) {
      --state->running_workers;
    }
  }
  state->idle_cv.notify_all();
}

}  // namespace cms::gateway
