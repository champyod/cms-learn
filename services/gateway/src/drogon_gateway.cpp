#include "drogon_gateway.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/api.hpp>
#include <cms/gateway/csp.hpp>
#include <cms/gateway/url.hpp>

#include "routes_internal.hpp"

namespace cms::gateway::server {
namespace {

constexpr std::size_t MAX_STATIC_BYTES = 8U * 1024U * 1024U;
constexpr std::int64_t STREAM_TICK_SECONDS = 1;

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string content_type_for(std::string_view path) {
  if (path.ends_with(".css")) {
    return "text/css; charset=utf-8";
  }
  if (path.ends_with(".js")) {
    return "text/javascript; charset=utf-8";
  }
  if (path.ends_with(".svg")) {
    return "image/svg+xml";
  }
  if (path.ends_with(".png")) {
    return "image/png";
  }
  if (path.ends_with(".ico")) {
    return "image/x-icon";
  }
  if (path.ends_with(".ttf")) {
    return "font/ttf";
  }
  if (path.ends_with(".txt")) {
    return "text/plain; charset=utf-8";
  }
  return {};
}

bool is_safe_static_path(std::string_view relative) {
  if (relative.empty() || relative.front() == '/' || relative.find('\\') != std::string_view::npos ||
      relative.find('\0') != std::string_view::npos || relative.find("..") != std::string_view::npos) {
    return false;
  }
  return std::all_of(relative.begin(), relative.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '/' || character == '-' ||
           character == '_' || character == '.';
  });
}

void add_checked_header(drogon::HttpResponse& response, const std::string& name,
                        const std::string& value) {
  if (is_safe_header_name(name) && is_safe_header_value(value)) {
    response.addHeader(name, value);
  }
}

class DrogonSseSink : public SseSink {
 public:
  explicit DrogonSseSink(std::shared_ptr<drogon::ResponseStreamPtr> stream)
      : stream_(std::move(stream)) {}

  bool send(std::string_view frame) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || !stream_ || !(*stream_)) {
      return false;
    }
    return (*stream_)->send(std::string(frame));
  }

  void close() override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!closed_ && stream_ && (*stream_)) {
      (*stream_)->close();
    }
    closed_ = true;
  }

 private:
  std::mutex mutex_;
  std::shared_ptr<drogon::ResponseStreamPtr> stream_;
  bool closed_{false};
};

}  // namespace

DrogonGateway::DrogonGateway(GatewayRouter& router, JudgeStreamHub& hub, std::string static_root)
    : router_(router), hub_(hub), static_root_(std::move(static_root)) {}

void DrogonGateway::register_routes(drogon::HttpAppFramework& app) {
  app.registerHandlerViaRegex(
      ".*",
      [this](drogon::HttpRequestPtr request)
          -> drogon::Task<drogon::HttpResponsePtr> { co_return co_await handle_http(request); });
  app.getLoop()->runEvery(static_cast<double>(STREAM_TICK_SECONDS), [this]() { hub_.tick(now_ms()); });
}

drogon::HttpResponsePtr DrogonGateway::to_http_response(const Response& response) {
  auto http_response = drogon::HttpResponse::newHttpResponse();
  http_response->setStatusCode(static_cast<drogon::HttpStatusCode>(response.status));
  http_response->setContentTypeCode(drogon::CT_CUSTOM);
  http_response->setContentTypeString(response.content_type);
  http_response->setBody(response.body);
  for (const Header& header : response.headers) {
    if (header.name == "Content-Type") {
      continue;
    }
    add_checked_header(*http_response, header.name, header.value);
  }
  return http_response;
}

std::string DrogonGateway::read_static_file(const std::string& path, std::size_t max_bytes) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return {};
  }
  std::string contents;
  char buffer[4096];
  while (input.read(buffer, static_cast<std::streamsize>(sizeof(buffer))) || input.gcount() > 0) {
    const auto count = input.gcount();
    if (count <= 0) {
      break;
    }
    if (contents.size() + static_cast<std::size_t>(count) > max_bytes) {
      return {};
    }
    contents.append(buffer, static_cast<std::size_t>(count));
  }
  return contents;
}

drogon::HttpResponsePtr DrogonGateway::handle_static(
    const drogon::HttpRequestPtr& request) const {
  constexpr std::string_view STATIC_PREFIX = "/static/";
  constexpr std::string_view FONTS_PREFIX = "/fonts/";
  const std::string& path = request->path();
  if (request->method() != drogon::Get) {
    Response refused = detail::error_page_response(405, "en", "Method not allowed",
                                                   "Static assets are read-only.");
    append_response_header(refused, "Allow", "GET");
    return to_http_response(refused);
  }
  std::string relative;
  if (path.rfind(STATIC_PREFIX, 0) == 0) {
    relative = path.substr(STATIC_PREFIX.size());
  } else if (path.rfind(FONTS_PREFIX, 0) == 0) {
    relative = "fonts/" + path.substr(FONTS_PREFIX.size());
  } else {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string content_type = content_type_for(relative);
  if (!is_safe_static_path(relative) || content_type.empty()) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string full_path = static_root_ + "/" + relative;
  std::error_code error;
  if (!std::filesystem::is_regular_file(full_path, error)) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  const std::string contents = read_static_file(full_path, MAX_STATIC_BYTES);
  if (contents.empty()) {
    return to_http_response(detail::error_page_response(404, "en", "Not found", "No such asset."));
  }
  auto response = drogon::HttpResponse::newHttpResponse();
  response->setStatusCode(drogon::k200OK);
  response->setContentTypeCode(drogon::CT_CUSTOM);
  response->setContentTypeString(content_type);
  response->setBody(contents);
  for (const Header& header : static_security_headers()) {
    add_checked_header(*response, header.name, header.value);
  }
  return response;
}

drogon::HttpResponsePtr DrogonGateway::stream_response(const Response& response,
                                                       std::uint64_t reservation_id) {
  auto http_response = drogon::HttpResponse::newAsyncStreamResponse(
      [this, response, reservation_id](drogon::ResponseStreamPtr stream) {
        auto shared_stream = std::make_shared<drogon::ResponseStreamPtr>(std::move(stream));
        auto sink = std::make_shared<DrogonSseSink>(shared_stream);
        auto attached = hub_.attach(reservation_id, sink, now_ms());
        if (!attached.has_value()) {
          hub_.release(reservation_id);
          const SseEvent rejected{"error",
                                  api::error_json("conflict", "stream capacity reached"), ""};
          static_cast<void>(sink->send(encode_sse(rejected)));
          sink->close();
          return;
        }
        if (!sink->send(": stream-open\n\n")) {
          hub_.unsubscribe(*attached);
        }
      },
      true);
  http_response->setStatusCode(static_cast<drogon::HttpStatusCode>(response.status));
  http_response->setContentTypeCode(drogon::CT_CUSTOM);
  http_response->setContentTypeString(response.content_type);
  for (const Header& header : response.headers) {
    if (header.name == "Content-Type") {
      continue;
    }
    add_checked_header(*http_response, header.name, header.value);
  }
  return http_response;
}

drogon::Task<drogon::HttpResponsePtr> DrogonGateway::handle_http(
    const drogon::HttpRequestPtr& request) {
  try {
    const std::string& path = request->path();
    if (path.rfind("/static/", 0) == 0 || path.rfind("/fonts/", 0) == 0) {
      co_return handle_static(request);
    }
    Request neutral;
    neutral.method = request->methodString();
    neutral.path = path;
    neutral.query_string = request->query();
    for (const auto& [name, value] : request->headers()) {
      neutral.headers.push_back(Header{name, value});
    }
    std::string cookie_header;
    for (const auto& [name, value] : request->cookies()) {
      if (!cookie_header.empty()) {
        cookie_header += "; ";
      }
      cookie_header += name;
      cookie_header.push_back('=');
      cookie_header += value;
    }
    if (!cookie_header.empty()) {
      neutral.headers.push_back(Header{"Cookie", cookie_header});
    }
    neutral.body = std::string(request->body());
    Response response = co_await router_.handle(neutral);
    if (response.is_sse) {
      bool is_probe = false;
      for (const Header& header : neutral.headers) {
        if (header.name.rfind("x-cms-sse-probe", 0) == 0 ||
            header.name.rfind("X-CMS-SSE-Probe", 0) == 0) {
          is_probe = header.value == "1";
        }
      }
      if (is_probe) {
        auto allowed = hub_.check_subscription(response.sse_session, response.sse_topic, now_ms());
        if (!allowed.has_value()) {
          const int status = allowed.error().code == ErrorCode::unavailable ? 503
                             : allowed.error().code == ErrorCode::permission_denied ? 403
                                                                                   : 429;
          Response refused;
          if (path.rfind("/api/v1/", 0) == 0) {
            refused = detail::api_error_response(status, detail::code_for(allowed.error().code),
                                                 detail::public_error_message(allowed.error()));
          } else {
            refused = detail::error_page_response(
                status, "en", status == 429 ? "Too many live streams" : "Live stream refused",
                detail::public_error_message(allowed.error()));
          }
          co_return to_http_response(refused);
        }
        Response probe_ok;
        probe_ok.status = 204;
        probe_ok.content_type = "text/plain; charset=utf-8";
        probe_ok.headers = static_security_headers();
        co_return to_http_response(probe_ok);
      }
      auto reservation = hub_.reserve(response.sse_session, response.sse_topic, now_ms());
      if (!reservation.has_value()) {
        const int status = reservation.error().code == ErrorCode::unavailable ? 503
                           : reservation.error().code == ErrorCode::permission_denied ? 403
                                                                                     : 429;
        Response refused;
        if (path.rfind("/api/v1/", 0) == 0) {
          refused = detail::api_error_response(status, detail::code_for(reservation.error().code),
                                               detail::public_error_message(reservation.error()));
        } else {
          refused = detail::error_page_response(
              status, "en", status == 429 ? "Too many live streams" : "Live stream refused",
              detail::public_error_message(reservation.error()));
        }
        co_return to_http_response(refused);
      }
      co_return stream_response(response, *reservation);
    }
    co_return to_http_response(response);
  } catch (const std::exception&) {
    co_return to_http_response(detail::error_page_response(
        500, "en", "Request failed", "The request could not be completed."));
  } catch (...) {
    co_return to_http_response(detail::error_page_response(
        500, "en", "Request failed", "The request could not be completed."));
  }
}

}  // namespace cms::gateway::server
