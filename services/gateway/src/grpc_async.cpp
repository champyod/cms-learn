#include "grpc_async.hpp"

namespace cms::gateway::live_detail {

GrpcCompletionQueue::GrpcCompletionQueue() : worker_([this]() { run(); }) {}

GrpcCompletionQueue::~GrpcCompletionQueue() {
  cq_.Shutdown();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void GrpcCompletionQueue::run() {
  void* tag = nullptr;
  bool ok = false;
  while (cq_.Next(&tag, &ok)) {
    if (tag == nullptr) {
      continue;
    }
    static_cast<GrpcTag*>(tag)->complete(ok);
  }
}

}  // namespace cms::gateway::live_detail
