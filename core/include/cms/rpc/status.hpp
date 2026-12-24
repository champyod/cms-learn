#pragma once

#include <grpcpp/grpcpp.h>

#include <cms/error.hpp>

namespace cms::rpc {

/// @brief Maps a core failure to the gRPC status code callers branch on.
/// @param error Core error with class and message.
/// @return gRPC status preserving the message.
[[nodiscard]] auto to_grpc_status(const Error& error) -> grpc::Status;

/// @brief Maps a gRPC status back to a core failure class.
/// @param status Status returned by a stub or service handler.
/// @return Core error. OK maps to internal because callers only convert failures.
[[nodiscard]] auto from_grpc_status(const grpc::Status& status) -> Error;

}  // namespace cms::rpc
