#pragma once

#include <condition_variable>
#include <coroutine>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include <grpcpp/grpcpp.h>

namespace cms::gateway::live_detail {

/// @brief Completion tag resumed by the shared gRPC completion queue thread.
struct GrpcTag {
  virtual ~GrpcTag() = default;
  virtual void complete(bool ok) = 0;
};

/// @brief One background thread draining completion tags for async unary gRPC calls.
class GrpcCompletionQueue {
 public:
  GrpcCompletionQueue();
  ~GrpcCompletionQueue();
  GrpcCompletionQueue(const GrpcCompletionQueue&) = delete;
  GrpcCompletionQueue& operator=(const GrpcCompletionQueue&) = delete;

  [[nodiscard]] grpc::CompletionQueue& cq() noexcept { return cq_; }

 private:
  void run();

  grpc::CompletionQueue cq_;
  std::thread worker_;
};

/// @brief Awaitable wrapper around one grpc::ClientAsyncResponseReader unary call.
template <class Response>
class UnaryCallAwaiter final : public GrpcTag {
 public:
  using Prepare = std::function<std::unique_ptr<grpc::ClientAsyncResponseReader<Response>>(
      grpc::CompletionQueue*)>;

  UnaryCallAwaiter(GrpcCompletionQueue& runner, Response& response, Prepare prepare)
      : runner_(&runner), response_(&response), prepare_(std::move(prepare)) {}

  bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> handle) {
    handle_ = handle;
    reader_ = prepare_(&runner_->cq());
    if (!reader_) {
      status_ = grpc::Status(grpc::StatusCode::INTERNAL, "gRPC async reader unavailable");
      return false;
    }
    reader_->StartCall();
    reader_->Finish(response_, &status_, static_cast<GrpcTag*>(this));
    return true;
  }

  grpc::Status await_resume() { return status_; }

  void complete(bool ok) override {
    if (!ok && status_.ok()) {
      status_ = grpc::Status(grpc::StatusCode::UNKNOWN, "gRPC completion failed");
    }
    const std::coroutine_handle<> target = handle_;
    target.resume();
  }

 private:
  GrpcCompletionQueue* runner_;
  Response* response_;
  Prepare prepare_;
  std::unique_ptr<grpc::ClientAsyncResponseReader<Response>> reader_;
  grpc::Status status_;
  std::coroutine_handle<> handle_{};
};

/// @brief Builds an awaiter for one async unary gRPC call on @p runner.
template <class Response, class Prepare>
UnaryCallAwaiter<Response> async_unary(GrpcCompletionQueue& runner, Response& response,
                                       Prepare&& prepare) {
  using Awaiter = UnaryCallAwaiter<Response>;
  return Awaiter(runner, response,
                 typename Awaiter::Prepare([prepare = std::forward<Prepare>(prepare)](
                                               grpc::CompletionQueue* cq) mutable {
                   return prepare(cq);
                 }));
}

}  // namespace cms::gateway::live_detail
