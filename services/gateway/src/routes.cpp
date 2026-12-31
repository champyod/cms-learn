#include <cms/gateway/routes.hpp>

#include <cctype>
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/gateway/api.hpp>
#include <cms/gateway/csp.hpp>
#include <cms/gateway/json.hpp>
#include <cms/gateway/pages.hpp>
#include <cms/gateway/url.hpp>

#include "routes_internal.hpp"

namespace cms::gateway {
namespace {

int hex_digit(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  return -1;
}

std::vector<std::string> split_pairs(std::string_view text) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('&', start);
    const std::string_view part =
        end == std::string_view::npos ? text.substr(start) : text.substr(start, end - start);
    if (!part.empty()) {
      parts.emplace_back(part);
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return parts;
}

std::string lowercase(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char character : text) {
    out.push_back(character >= 'A' && character <= 'Z'
                      ? static_cast<char>(character - 'A' + 'a')
                      : character);
  }
  return out;
}

bool constant_time_equal(std::string_view left, std::string_view right) {
  if (left.empty() || left.size() != right.size()) {
    return false;
  }
  return sodium_memcmp(left.data(), right.data(), left.size()) == 0;
}

bool is_safe_cookie_value(std::string_view value) {
  if (value.empty() || value.size() > 256) {
    return false;
  }
  for (const char character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte >= 0x7fU || character == ';' || character == ',' ||
        character == '"' || character == '\\') {
      return false;
    }
  }
  return true;
}

}  // namespace

Request make_request(std::string method, std::string target, std::vector<Header> headers,
                     std::string body) {
  Request request;
  request.method = std::move(method);
  const std::size_t question = target.find('?');
  if (question == std::string::npos) {
    request.path = std::move(target);
  } else {
    request.path = target.substr(0, question);
    request.query_string = target.substr(question + 1);
  }
  request.headers = std::move(headers);
  request.body = std::move(body);
  return request;
}

std::string header_value(const Request& request, std::string_view name) {
  const std::string wanted = lowercase(name);
  for (const Header& header : request.headers) {
    if (lowercase(header.name) == wanted) {
      return header.value;
    }
  }
  return {};
}

std::string percent_decode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t index = 0; index < text.size(); ++index) {
    const char character = text[index];
    if (character == '+') {
      out.push_back(' ');
      continue;
    }
    if (character == '%' && index + 2 < text.size()) {
      const int high = hex_digit(text[index + 1]);
      const int low = hex_digit(text[index + 2]);
      if (high >= 0 && low >= 0) {
        out.push_back(static_cast<char>((static_cast<unsigned int>(high) << 4U) |
                                        static_cast<unsigned int>(low)));
        index += 2;
        continue;
      }
    }
    out.push_back(character);
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> parse_pairs(std::string_view text) {
  std::vector<std::pair<std::string, std::string>> pairs;
  for (const std::string& part : split_pairs(text)) {
    const std::size_t equals = part.find('=');
    if (equals == std::string::npos) {
      pairs.emplace_back(percent_decode(part), std::string());
    } else {
      pairs.emplace_back(percent_decode(std::string_view(part).substr(0, equals)),
                         percent_decode(std::string_view(part).substr(equals + 1)));
    }
  }
  return pairs;
}

std::string query_value(const Request& request, std::string_view key) {
  for (const auto& [name, value] : parse_pairs(request.query_string)) {
    if (name == key) {
      return value;
    }
  }
  return {};
}

std::string form_value(const Request& request, std::string_view key) {
  for (const auto& [name, value] : parse_pairs(request.body)) {
    if (name == key) {
      return value;
    }
  }
  return {};
}

std::string cookie_value(const Request& request, std::string_view name) {
  const std::string cookie = header_value(request, "Cookie");
  std::size_t start = 0;
  while (start < cookie.size()) {
    const std::size_t semicolon = cookie.find(';', start);
    const std::string_view part =
        semicolon == std::string::npos ? std::string_view(cookie).substr(start)
                                       : std::string_view(cookie).substr(start, semicolon - start);
    const std::size_t equals = part.find('=');
    if (equals != std::string_view::npos) {
      std::string_view key = part.substr(0, equals);
      while (!key.empty() && key.front() == ' ') {
        key.remove_prefix(1);
      }
      if (key == name) {
        return std::string(part.substr(equals + 1));
      }
    }
    if (semicolon == std::string::npos) {
      break;
    }
    start = semicolon + 1;
  }
  return {};
}

std::string json_field(std::string_view json, std::string_view key) {
  std::vector<std::pair<std::string, std::string>> fields;
  if (!parse_flat_json_strings(json, fields)) {
    return {};
  }
  for (const auto& [name, value] : fields) {
    if (name == key) {
      return value;
    }
  }
  return {};
}

namespace {

thread_local std::string g_request_id;

bool is_valid_request_id(std::string_view value) {
  if (value.empty() || value.size() > 128) {
    return false;
  }
  for (const char character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte <= 0x20U || byte >= 0x7fU) {
      return false;
    }
  }
  return true;
}

std::string generate_request_id() {
  unsigned char bytes[16];
  randombytes_buf(bytes, sizeof(bytes));
  char hex[sizeof(bytes) * 2 + 1];
  sodium_bin2hex(hex, sizeof(hex), bytes, sizeof(bytes));
  return std::string(hex, sizeof(bytes) * 2);
}

class RequestIdScope {
 public:
  explicit RequestIdScope(std::string value) : previous_(std::move(g_request_id)) {
    g_request_id = std::move(value);
  }
  ~RequestIdScope() { g_request_id = std::move(previous_); }
  RequestIdScope(const RequestIdScope&) = delete;
  RequestIdScope& operator=(const RequestIdScope&) = delete;

 private:
  std::string previous_;
};

}  // namespace

std::string current_request_id() { return g_request_id; }

GatewayRouter::GatewayRouter(GatewayServices services, GatewayConfig config,
                             JudgeEventBridge* judge_bridge)
    : services_(services),
      config_(std::move(config)),
      judge_bridge_(judge_bridge) {}

Task<Response> GatewayRouter::handle(const Request& request) {
  const std::string incoming_id = header_value(request, "X-Request-Id");
  RequestIdScope request_id_scope(is_valid_request_id(incoming_id) ? incoming_id
                                                                   : generate_request_id());
  detail::RouterState state{services_, config_, std::nullopt, std::nullopt, "en", judge_bridge_};
  try {
    if (request.path.empty() || request.path.front() != '/' ||
        request.path.find('\0') != std::string::npos) {
      co_return detail::error_page_response(400, config_.default_locale, "Bad request",
                                            "The request target is not a valid path.");
    }
    for (const std::string& segment : detail::path_segments(request.path)) {
      if (!is_safe_path_segment(segment)) {
        co_return detail::error_page_response(400, config_.default_locale, "Bad request",
                                              "The request path contains an invalid segment.");
      }
    }
    if (request.path == "/healthz") {
      Response health;
      health.status = request.method == "GET" || request.method == "HEAD" ? 200 : 405;
      health.content_type = "text/plain; charset=utf-8";
      health.headers = static_security_headers();
      append_response_header(health, "Content-Type", health.content_type);
      if (health.status == 405) {
        append_response_header(health, "Allow", "GET, HEAD");
      } else {
        health.body = "ok\n";
      }
      co_return health;
    }
    Response response;
    if (request.path == "/api/v1" || request.path.rfind("/api/v1/", 0) == 0) {
      response = co_await detail::route_api(state, request);
    } else if (request.path == "/auth" || request.path.rfind("/auth/", 0) == 0) {
      response = co_await detail::route_auth(state, request);
    } else {
      response = co_await detail::route_pages(state, request);
    }
    if (state.rotated_session.has_value()) {
      bool has_session_cookie = false;
      for (const Header& header : response.headers) {
        if (lowercase(header.name) == "set-cookie" &&
            header.value.rfind(std::string(detail::SESSION_COOKIE_NAME) + "=", 0) == 0) {
          has_session_cookie = true;
        }
      }
      if (!has_session_cookie) {
        auto refreshed = detail::cookie_header(*state.rotated_session);
        if (!refreshed.empty()) {
          append_response_header(response, refreshed.front().name, refreshed.front().value);
        }
      }
      if (state.rotated_csrf.has_value()) {
        bool has_csrf_cookie = false;
        for (const Header& header : response.headers) {
          if (lowercase(header.name) == "set-cookie" &&
              header.value.rfind(std::string(detail::CSRF_COOKIE_NAME) + "=", 0) == 0) {
            has_csrf_cookie = true;
          }
        }
        if (!has_csrf_cookie) {
          auto refreshed = detail::named_cookie_header(
              detail::CSRF_COOKIE_NAME, *state.rotated_csrf, detail::SESSION_MAX_AGE_SECONDS);
          if (!refreshed.empty()) {
            append_response_header(response, refreshed.front().name, refreshed.front().value);
          }
        }
      }
    }
    for (Header& header : response.headers) {
      if (lowercase(header.name) == "content-language") {
        header.value = state.content_language;
      }
    }
    co_return response;
  } catch (const std::invalid_argument&) {
    co_return detail::error_page_response(400, config_.default_locale, "Bad request",
                                          "The request could not be processed.");
  } catch (...) {
    co_return detail::error_page_response(500, config_.default_locale, "Request failed",
                                          "The request could not be completed.");
  }
}

namespace detail {

Response html_response(int status, const ui::Html& body, const std::vector<Header>& extra) {
  Response response;
  response.status = status;
  response.content_type = "text/html; charset=utf-8";
  response.headers = html_security_headers();
  append_response_header(response, "Content-Type", response.content_type);
  append_response_header(response, "Content-Language", "en");
  for (const Header& header : extra) {
    append_response_header(response, header.name, header.value);
  }
  response.body = std::string(body.str());
  return response;
}

Response error_page_response(int status, std::string_view locale, std::string_view title,
                             std::string_view message, const SessionActor* actor,
                             std::string_view raw_query) {
  const SessionActor empty;
  return html_response(status, pages::error_page(status, locale, title, message,
                                                 actor == nullptr ? empty : *actor, raw_query));
}

Response redirect_response(std::string location, int status, const std::vector<Header>& extra) {
  Response response;
  response.status = status;
  response.content_type = "text/html; charset=utf-8";
  response.headers = html_security_headers();
  append_response_header(response, "Content-Type", response.content_type);
  append_response_header(response, "Location", std::move(location));
  for (const Header& header : extra) {
    append_response_header(response, header.name, header.value);
  }
  return response;
}

Response json_response(int status, std::string body, const std::vector<Header>& extra) {
  Response response;
  response.status = status;
  response.content_type = "application/json; charset=utf-8";
  response.headers = api_security_headers();
  append_response_header(response, "Content-Type", response.content_type);
  append_response_header(response, "Content-Language", "en");
  for (const Header& header : extra) {
    append_response_header(response, header.name, header.value);
  }
  response.body = std::move(body);
  return response;
}

Response api_error_response(int status, std::string_view code, std::string_view message,
                            const std::vector<Header>& extra) {
  Response response = json_response(status, api::error_json(code, message), extra);
  if (status == 401) {
    append_response_header(response, "WWW-Authenticate", "Bearer realm=\"cms-learn\"");
  }
  return response;
}

Response sse_response(std::string topic, std::string session, const SessionActor& actor,
                      std::string submission_id, std::int64_t after_seq,
                      const SubmissionStatus* snapshot) {
  Response response;
  response.status = 200;
  response.content_type = "text/event-stream; charset=utf-8";
  response.headers = sse_headers();
  append_response_header(response, "Content-Type", response.content_type);
  response.is_sse = true;
  response.sse_topic = std::move(topic);
  response.sse_session = std::move(session);
  response.sse_submission_id = std::move(submission_id);
  response.sse_actor = actor;
  response.sse_after_seq = after_seq < 0 ? 0 : after_seq;
  if (snapshot != nullptr) {
    response.sse_snapshot = api::submission_status_json(*snapshot);
    if (snapshot->last_seq > response.sse_after_seq) {
      response.sse_after_seq = snapshot->last_seq;
    }
    if (snapshot->last_seq > 0 && !snapshot->run_id.empty()) {
      response.sse_snapshot_id =
          snapshot->run_id + ":" + std::to_string(snapshot->last_seq);
    }
  }
  return response;
}

namespace {

std::int64_t parse_event_seq(std::string_view text) {
  if (text.empty() || text.size() > 18) {
    return 0;
  }
  for (const char character : text) {
    if (character < '0' || character > '9') {
      return 0;
    }
  }
  std::int64_t value = 0;
  const auto [ptr, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || ptr != text.data() + text.size() || value < 0) {
    return 0;
  }
  return value;
}

}  // namespace

std::int64_t parse_stream_cursor(const Request& request, std::string_view job_id) {
  const std::string last_event_id = header_value(request, "Last-Event-ID");
  if (!last_event_id.empty()) {
    if (last_event_id.size() > 256) {
      return 0;
    }
    const std::size_t colon = last_event_id.rfind(':');
    if (colon == std::string::npos) {
      return parse_event_seq(last_event_id);
    }
    const std::string_view id_part = std::string_view(last_event_id).substr(0, colon);
    const std::string_view seq_part = std::string_view(last_event_id).substr(colon + 1);
    if (!job_id.empty() && !id_part.empty() && id_part != job_id) {
      return 0;
    }
    return parse_event_seq(seq_part);
  }
  for (const std::string_view key : {"after_event_seq", "cursor"}) {
    const std::string value = query_value(request, key);
    if (!value.empty()) {
      return parse_event_seq(value);
    }
  }
  return 0;
}

int status_for(ErrorCode code) {
  switch (code) {
    case ErrorCode::invalid_argument:
      return 400;
    case ErrorCode::not_found:
      return 404;
    case ErrorCode::permission_denied:
      return 403;
    case ErrorCode::conflict:
      return 409;
    case ErrorCode::unavailable:
      return 503;
    case ErrorCode::internal:
      return 500;
  }
  return 500;
}

std::string code_for(ErrorCode code) {
  switch (code) {
    case ErrorCode::invalid_argument:
      return "invalid_argument";
    case ErrorCode::not_found:
      return "not_found";
    case ErrorCode::permission_denied:
      return "permission_denied";
    case ErrorCode::conflict:
      return "conflict";
    case ErrorCode::unavailable:
      return "unavailable";
    case ErrorCode::internal:
      return "internal";
  }
  return "internal";
}

std::string sse_session_key(const SessionActor& actor) {
  if (!actor.stable_session_id.empty()) {
    return actor.stable_session_id;
  }
  if (!actor.session_token.empty()) {
    return actor.session_token;
  }
  return actor.principal_id;
}

std::string public_error_message(const Error& error) {
  switch (error.code) {
    case ErrorCode::invalid_argument:
      return "The request contains invalid input.";
    case ErrorCode::not_found:
      return "The requested item was not found.";
    case ErrorCode::permission_denied:
      return "You do not have permission to do that.";
    case ErrorCode::conflict:
      return "That action conflicts with the current state.";
    case ErrorCode::unavailable:
      return "The service is temporarily unavailable.";
    case ErrorCode::internal:
      return "The request could not be completed.";
  }
  return "The request could not be completed.";
}

Response error_from_backend(const Error& error, std::string_view locale,
                            const SessionActor* actor) {
  const int status = status_for(error.code);
  const std::string title = status == 404 ? "Not found"
                            : status == 403 ? "Access denied"
                            : status == 503 ? "Service unavailable"
                            : status == 429 ? "Too many requests"
                                            : "Request failed";
  return error_page_response(status, locale, title, public_error_message(error), actor);
}

std::string locale_of(const Request& request, const SessionActor* actor,
                      const GatewayConfig& config) {
  std::string requested = query_value(request, "lang");
  const std::string requested_lower = lowercase(requested);
  if (requested_lower == "th" || requested_lower.rfind("th-", 0) == 0) {
    return "th";
  }
  if (requested_lower == "en" || requested_lower.rfind("en-", 0) == 0) {
    return "en";
  }
  std::string accept = header_value(request, "Accept-Language");
  while (!accept.empty()) {
    const std::size_t comma = accept.find(',');
    std::string token = comma == std::string::npos ? accept : accept.substr(0, comma);
    const std::size_t semi = token.find(';');
    if (semi != std::string::npos) {
      token.resize(semi);
    }
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) {
      token.erase(token.begin());
    }
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
      token.pop_back();
    }
    const std::string lowered = lowercase(token);
    if (lowered.rfind("th", 0) == 0) {
      return "th";
    }
    if (lowered.rfind("en", 0) == 0) {
      return "en";
    }
    if (comma == std::string::npos) {
      break;
    }
    accept = accept.substr(comma + 1);
  }
  if (actor != nullptr && (actor->locale == "th" || actor->locale == "en")) {
    return actor->locale;
  }
  return config.default_locale == "th" ? "th" : "en";
}

namespace {

bool is_valid_locale_tag(std::string_view tag) {
  if (tag.size() < 2 || tag.size() > 64) {
    return false;
  }
  std::size_t pos = 0;
  std::size_t primary_len = 0;
  while (pos < tag.size() && tag[pos] != '-') {
    if (tag[pos] < 'a' || tag[pos] > 'z') {
      return false;
    }
    ++pos;
    ++primary_len;
  }
  if (primary_len < 2 || primary_len > 3) {
    return false;
  }
  while (pos < tag.size()) {
    if (tag[pos] != '-') {
      return false;
    }
    ++pos;
    std::size_t sub_len = 0;
    while (pos < tag.size() && tag[pos] != '-') {
      const char ch = tag[pos];
      const bool alnum = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9');
      if (!alnum) {
        return false;
      }
      ++pos;
      ++sub_len;
    }
    if (sub_len < 2 || sub_len > 8) {
      return false;
    }
  }
  return true;
}

std::string first_accept_language_tag(const Request& request) {
  std::string accept = header_value(request, "Accept-Language");
  while (!accept.empty()) {
    const std::size_t comma = accept.find(',');
    std::string token = comma == std::string::npos ? accept : accept.substr(0, comma);
    const std::size_t semi = token.find(';');
    if (semi != std::string::npos) {
      token.resize(semi);
    }
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) {
      token.erase(token.begin());
    }
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
      token.pop_back();
    }
    if (!token.empty()) {
      return lowercase(token);
    }
    if (comma == std::string::npos) {
      break;
    }
    accept = accept.substr(comma + 1);
  }
  return {};
}

}  // namespace

std::string locale_tag_of(const Request& request, const SessionActor* actor,
                          const GatewayConfig& config, std::string_view explicit_tag) {
  std::string candidate = explicit_tag.empty() ? query_value(request, "locale_tag")
                                               : std::string(explicit_tag);
  if (candidate.empty()) {
    candidate = query_value(request, "lang");
  }
  if (candidate.empty()) {
    candidate = first_accept_language_tag(request);
  }
  if (candidate.empty() && actor != nullptr) {
    candidate = actor->locale;
  }
  if (candidate.empty()) {
    candidate = config.default_locale;
  }
  candidate = lowercase(candidate);
  if (is_valid_locale_tag(candidate)) {
    return candidate;
  }
  return locale_of(request, actor, config);
}

std::vector<std::string> path_segments(std::string_view path) {
  std::vector<std::string> segments;
  std::size_t start = 0;
  while (start < path.size()) {
    while (start < path.size() && path[start] == '/') {
      ++start;
    }
    if (start >= path.size()) {
      break;
    }
    const std::size_t end = path.find('/', start);
    const std::string_view segment =
        end == std::string_view::npos ? path.substr(start) : path.substr(start, end - start);
    segments.push_back(percent_decode(segment));
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return segments;
}

std::vector<Header> cookie_header(const std::string& token) {
  if (!is_safe_cookie_value(token)) {
    return {};
  }
  return {Header{"Set-Cookie", std::string(SESSION_COOKIE_NAME) + "=" + token +
                                  "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=" +
                                  std::string(SESSION_MAX_AGE_SECONDS)}};
}

std::vector<Header> named_cookie_header(std::string_view name, std::string_view value,
                                        std::string_view max_age) {
  if (name.empty() || !is_safe_cookie_value(value)) {
    return {};
  }
  for (const char character : name) {
    const bool valid = (character >= 'a' && character <= 'z') ||
                       (character >= 'A' && character <= 'Z') ||
                       (character >= '0' && character <= '9') || character == '-' ||
                       character == '_';
    if (!valid) {
      return {};
    }
  }
  return {Header{"Set-Cookie", std::string(name) + "=" + std::string(value) +
                                  "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=" +
                                  std::string(max_age)}};
}

std::vector<Header> clear_cookie_header(std::string_view name) {
  return {Header{"Set-Cookie", std::string(name) +
                                  "=; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=0"}};
}

std::vector<Header> clear_session_cookie_header() {
  std::vector<Header> headers = clear_cookie_header(SESSION_COOKIE_NAME);
  for (const Header& header : clear_cookie_header(CSRF_COOKIE_NAME)) {
    headers.push_back(header);
  }
  return headers;
}

Response session_redirect(std::string location, const std::string& token,
                          std::string_view locale, std::string_view csrf_token,
                          std::vector<Header> extra) {
  auto cookie = cookie_header(token);
  if (cookie.empty()) {
    Response response = error_page_response(
        500, locale, "Session error",
        "The session could not be established. Sign in again.");
    append_response_header(response, "Cache-Control", "no-store");
    return response;
  }
  extra.push_back(cookie.front());
  if (!csrf_token.empty()) {
    auto csrf_cookie =
        named_cookie_header(CSRF_COOKIE_NAME, csrf_token, SESSION_MAX_AGE_SECONDS);
    if (!csrf_cookie.empty()) {
      extra.push_back(csrf_cookie.front());
    }
  }
  return redirect_response(std::move(location), 303, extra);
}

bool is_state_changing_request(const Request& request) {
  return request.method != "GET" && request.method != "HEAD" && request.method != "OPTIONS";
}

RequestContext request_context(const Request& request, bool is_state_changing,
                               std::string_view idempotency_key) {
  RequestContext context;
  context.user_agent = header_value(request, "User-Agent");
  context.client_ip = request.client_ip;
  context.sec_fetch_site = header_value(request, "Sec-Fetch-Site");
  context.origin = header_value(request, "Origin");
  context.request_id = current_request_id();
  context.is_state_changing = is_state_changing;
  context.csrf_token = header_value(request, "X-CSRF-Token");
  if (context.csrf_token.empty()) {
    context.csrf_token = form_value(request, "csrf_token");
  }
  if (context.csrf_token.empty()) {
    context.csrf_token = json_field(request.body, "csrf_token");
  }
  context.idempotency_key = std::string(idempotency_key);
  if (context.idempotency_key.empty()) {
    context.idempotency_key = header_value(request, "Idempotency-Key");
  }
  return context;
}

Task<Result<std::optional<SessionActor>>> cookie_actor(RouterState& state,
                                                       const Request& request) {
  const std::string token = cookie_value(request, SESSION_COOKIE_NAME);
  if (token.empty()) {
    co_return Result<std::optional<SessionActor>>{std::nullopt};
  }
  const RequestContext context =
      request_context(request, is_state_changing_request(request));
  auto result = co_await state.services.auth->verify_session(token, context);
  if (!result.has_value()) {
    if (result.error().code == ErrorCode::permission_denied) {
      if (result.error().message.rfind("csrf", 0) == 0 ||
          result.error().message.rfind("origin", 0) == 0 ||
          result.error().message.rfind("fetch_site", 0) == 0) {
        co_return std::unexpected(result.error());
      }
      co_return Result<std::optional<SessionActor>>{std::nullopt};
    }
    co_return std::unexpected(result.error());
  }
  if (result->session_token.empty()) {
    result->session_token = token;
  } else if (result->session_token != token) {
    state.rotated_session = result->session_token;
    if (!result->csrf_token.empty()) {
      state.rotated_csrf = result->csrf_token;
    }
  }
  if (result->csrf_token.empty()) {
    result->csrf_token = cookie_value(request, CSRF_COOKIE_NAME);
  }
  co_return Result<std::optional<SessionActor>>{*result};
}

Task<Result<ApiAuth>> api_actor(RouterState& state, const Request& request) {
  bool has_authorization = false;
  std::string authorization;
  for (const Header& header : request.headers) {
    if (lowercase(header.name) == "authorization") {
      has_authorization = true;
      authorization = header.value;
      break;
    }
  }
  if (has_authorization) {
    constexpr std::string_view BEARER_PREFIX = "bearer ";
    if (authorization.size() >= BEARER_PREFIX.size() &&
        lowercase(std::string_view(authorization).substr(0, BEARER_PREFIX.size())) ==
            BEARER_PREFIX) {
      std::string token = authorization.substr(BEARER_PREFIX.size());
      while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) {
        token.erase(token.begin());
      }
      while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
        token.pop_back();
      }
      if (token.empty()) {
        co_return Result<ApiAuth>{ApiAuth{std::nullopt, true}};
      }
      auto result = co_await state.services.auth->verify_api_token(token);
      if (!result.has_value()) {
        if (result.error().code == ErrorCode::permission_denied) {
          co_return Result<ApiAuth>{ApiAuth{std::nullopt, true}};
        }
        co_return std::unexpected(result.error());
      }
      if (result->session_token.empty()) {
        result->session_token = token;
      }
      if (result->stable_session_id.empty()) {
        result->stable_session_id = "api:" + token;
      }
      co_return Result<ApiAuth>{ApiAuth{*result, true}};
    }
    co_return Result<ApiAuth>{ApiAuth{std::nullopt, true}};
  }
  auto cookie = co_await cookie_actor(state, request);
  if (!cookie.has_value()) {
    co_return std::unexpected(cookie.error());
  }
  if (cookie->has_value() && (*cookie)->stable_session_id.empty()) {
    (*cookie)->stable_session_id = (*cookie)->session_token;
  }
  co_return Result<ApiAuth>{ApiAuth{*cookie, false}};
}

Result<void> check_origin(const Request& request, const GatewayConfig& config) {
  const std::string fetch_site = header_value(request, "Sec-Fetch-Site");
  if (!fetch_site.empty()) {
    if (fetch_site == "same-origin") {
      return {};
    }
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "cross-site request refused"));
  }
  const std::string origin = header_value(request, "Origin");
  if (origin.empty() || config.public_origin.empty() || origin != config.public_origin) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "request origin refused"));
  }
  return {};
}

Result<void> check_csrf(const Request& request, const SessionActor& actor,
                        const GatewayConfig& config, bool via_bearer) {
  if (via_bearer) {
    return {};
  }
  auto origin = check_origin(request, config);
  if (!origin.has_value()) {
    return origin;
  }
  if (actor.csrf_token.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "CSRF token is not established"));
  }
  std::string token = header_value(request, "X-CSRF-Token");
  if (token.empty()) {
    token = form_value(request, "csrf_token");
  }
  if (token.empty()) {
    token = json_field(request.body, "csrf_token");
  }
  if (!constant_time_equal(actor.csrf_token, token)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "CSRF token mismatch"));
  }
  return {};
}

}  // namespace detail
}  // namespace cms::gateway
