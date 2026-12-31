#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <cms/gateway/backend.hpp>

namespace cms::gateway {

/// @brief One HTTP response or request header.
struct Header {
  std::string name;
  std::string value;
};

/// @brief The transport-neutral response the router produces.
struct Response {
  int status{200};
  std::string content_type{"text/html; charset=utf-8"};
  std::vector<Header> headers;
  std::string body;
  bool is_sse{false};
  std::string sse_topic;
  std::string sse_session;
  std::string sse_submission_id;
  std::optional<SessionActor> sse_actor;
  std::int64_t sse_after_seq{0};
  std::string sse_snapshot;
  std::string sse_snapshot_id;
};

}  // namespace cms::gateway
