#pragma once

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <string>
#include <string_view>
#include <cstdint>

#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>

namespace cms::gateway::server {

/// @brief Adapts the transport-neutral router and SSE hub to Drogon HTTP.
class DrogonGateway {
 public:
  DrogonGateway(GatewayRouter& router, JudgeStreamHub& hub, std::string static_root);

  /// @brief Registers the catch-all HTTP handler and stream maintenance timer.
  void register_routes(drogon::HttpAppFramework& app);

  /// @brief Converts a router response to a Drogon response.
  [[nodiscard]] static drogon::HttpResponsePtr to_http_response(const Response& response);

 private:
  drogon::Task<drogon::HttpResponsePtr> handle_http(const drogon::HttpRequestPtr& request);
  [[nodiscard]] drogon::HttpResponsePtr handle_static(const drogon::HttpRequestPtr& request) const;
  [[nodiscard]] drogon::HttpResponsePtr stream_response(const Response& response,
                                                        std::uint64_t reservation_id);
  [[nodiscard]] static std::string read_static_file(const std::string& path,
                                                    std::size_t max_bytes);

  GatewayRouter& router_;
  JudgeStreamHub& hub_;
  std::string static_root_;
};

}  // namespace cms::gateway::server
