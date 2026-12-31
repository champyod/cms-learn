#include <cms/rpc/status.hpp>

namespace cms::rpc {

auto to_grpc_status(const Error& error) -> grpc::Status {
  grpc::StatusCode code = grpc::StatusCode::INTERNAL;
  switch (error.code) {
    case ErrorCode::invalid_argument:
      code = grpc::StatusCode::INVALID_ARGUMENT;
      break;
    case ErrorCode::not_found:
      code = grpc::StatusCode::NOT_FOUND;
      break;
    case ErrorCode::permission_denied:
      code = grpc::StatusCode::PERMISSION_DENIED;
      break;
    case ErrorCode::conflict:
      code = grpc::StatusCode::ABORTED;
      break;
    case ErrorCode::unavailable:
      code = grpc::StatusCode::UNAVAILABLE;
      break;
    case ErrorCode::internal:
      code = grpc::StatusCode::INTERNAL;
      break;
  }
  return grpc::Status(code, error.message);
}

auto from_grpc_status(const grpc::Status& status) -> Error {
  ErrorCode code = ErrorCode::internal;
  switch (status.error_code()) {
    case grpc::StatusCode::INVALID_ARGUMENT:
    case grpc::StatusCode::OUT_OF_RANGE:
    case grpc::StatusCode::FAILED_PRECONDITION:
      code = status.error_code() == grpc::StatusCode::FAILED_PRECONDITION
                 ? ErrorCode::conflict
                 : ErrorCode::invalid_argument;
      break;
    case grpc::StatusCode::NOT_FOUND:
      code = ErrorCode::not_found;
      break;
    case grpc::StatusCode::PERMISSION_DENIED:
    case grpc::StatusCode::UNAUTHENTICATED:
      code = ErrorCode::permission_denied;
      break;
    case grpc::StatusCode::ALREADY_EXISTS:
    case grpc::StatusCode::ABORTED:
      code = ErrorCode::conflict;
      break;
    case grpc::StatusCode::UNAVAILABLE:
    case grpc::StatusCode::DEADLINE_EXCEEDED:
      code = ErrorCode::unavailable;
      break;
    default:
      code = ErrorCode::internal;
      break;
  }
  return Error::make(code, status.error_message().empty() ? status.error_details()
                                                          : status.error_message());
}

}  // namespace cms::rpc
