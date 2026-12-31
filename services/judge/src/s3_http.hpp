#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/error.hpp>

namespace cms::judge::runtime::detail {

/// @brief Status and body of one S3 HTTP exchange.
struct HttpResponse {
  int status{0};
  std::string body;
};

/// @brief Performs one HTTP/HTTPS exchange under a single wall-clock deadline.
[[nodiscard]] auto http_request(bool tls, const std::string& host, const std::string& port,
                                std::string_view method, std::string_view path,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string_view body, std::size_t max_body_bytes,
                                std::int32_t deadline_seconds,
                                const std::string& ca_file = {}) -> Result<HttpResponse>;

}  // namespace cms::judge::runtime::detail
