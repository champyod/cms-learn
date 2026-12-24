#pragma once

#include <string>
#include <vector>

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
};

}  // namespace cms::gateway
