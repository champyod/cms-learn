#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/response.hpp>
#include <cms/gateway/sse.hpp>

namespace cms::gateway {

/// @brief Request fields the router needs, independent of any HTTP framework.
struct Request {
  std::string method;
  std::string path;
  std::string query_string;
  std::vector<Header> headers;
  std::string body;
  std::string client_ip;
};

/// @brief Builds a request from a method, target and optional headers or body.
[[nodiscard]] Request make_request(std::string method, std::string target,
                                   std::vector<Header> headers = {}, std::string body = {});

/// @brief Returns a header value case-insensitively.
[[nodiscard]] std::string header_value(const Request& request, std::string_view name);

/// @brief Returns a decoded query parameter value.
[[nodiscard]] std::string query_value(const Request& request, std::string_view key);

/// @brief Returns a decoded form field value.
[[nodiscard]] std::string form_value(const Request& request, std::string_view key);

/// @brief Returns a cookie value by name.
[[nodiscard]] std::string cookie_value(const Request& request, std::string_view name);

/// @brief Percent-decodes a component.
[[nodiscard]] std::string percent_decode(std::string_view text);

/// @brief Transport-neutral router for every SSR page and /api/v1 endpoint.
class GatewayRouter {
 public:
  GatewayRouter(GatewayServices services, GatewayConfig config,
                JudgeEventBridge* judge_bridge = nullptr);

  /// @brief Routes one request and renders its response.
  Task<Response> handle(const Request& request);

  /// @brief Returns the injected services.
  [[nodiscard]] GatewayServices services() const { return services_; }

  /// @brief Returns the gateway configuration.
  [[nodiscard]] const GatewayConfig& config() const { return config_; }

 private:
  GatewayServices services_;
  GatewayConfig config_;
  JudgeEventBridge* judge_bridge_{nullptr};
};

/// @brief Returns the correlation id for the request currently being handled.
[[nodiscard]] std::string current_request_id();

/// @brief Parses a form-urlencoded or query string into decoded key/value pairs.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> parse_pairs(std::string_view text);

/// @brief Extracts one flat JSON string field or empty when absent.
[[nodiscard]] std::string json_field(std::string_view json, std::string_view key);

}  // namespace cms::gateway
