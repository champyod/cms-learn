#pragma once

#include <string>

namespace cms::control {

/// @brief Optional idempotency and tracing metadata passed on mutating control operations.
struct MutationCallContext {
  std::string caller_service;
  std::string idempotency_key;
  std::string request_id;
  std::string traceparent;
};

}  // namespace cms::control
