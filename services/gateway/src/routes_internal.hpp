#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/components.hpp>
#include <cms/gateway/response.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/url.hpp>

namespace cms::gateway::detail {

inline constexpr std::string_view SESSION_COOKIE_NAME = "__Host-cms_session";
inline constexpr std::string_view CSRF_COOKIE_NAME = "__Host-cms_csrf";
inline constexpr std::string_view TOTP_COOKIE_NAME = "__Host-cms_totp";
inline constexpr std::string_view PASSKEY_COOKIE_NAME = "__Host-cms_passkey";
inline constexpr std::string_view SESSION_MAX_AGE_SECONDS = "1800";
inline constexpr std::string_view TOTP_MAX_AGE_SECONDS = "600";

struct RouterState {
  GatewayServices services;
  GatewayConfig config;
  std::optional<std::string> rotated_session;
  std::optional<std::string> rotated_csrf;
  std::string content_language{"en"};
  JudgeEventBridge* judge_bridge{nullptr};
};

struct ApiAuth {
  std::optional<SessionActor> actor;
  bool via_bearer{false};
};

[[nodiscard]] Response html_response(int status, const ui::Html& body,
                                     const std::vector<Header>& extra = {});
[[nodiscard]] Response error_page_response(int status, std::string_view locale,
                                           std::string_view title, std::string_view message,
                                           const SessionActor* actor = nullptr,
                                           std::string_view raw_query = "");
[[nodiscard]] Response redirect_response(std::string location, int status = 303,
                                         const std::vector<Header>& extra = {});
[[nodiscard]] Response json_response(int status, std::string body,
                                     const std::vector<Header>& extra = {});
[[nodiscard]] Response api_error_response(int status, std::string_view code,
                                          std::string_view message,
                                          const std::vector<Header>& extra = {});
[[nodiscard]] Response sse_response(std::string topic, std::string session,
                                    const SessionActor& actor, std::string submission_id,
                                    std::int64_t after_seq = 0,
                                    const SubmissionStatus* snapshot = nullptr);
[[nodiscard]] std::int64_t parse_stream_cursor(const Request& request, std::string_view job_id);
[[nodiscard]] Response error_from_backend(const Error& error, std::string_view locale,
                                          const SessionActor* actor = nullptr);
[[nodiscard]] std::string public_error_message(const Error& error);
[[nodiscard]] std::string locale_of(const Request& request, const SessionActor* actor,
                                    const GatewayConfig& config);
[[nodiscard]] std::string locale_tag_of(const Request& request, const SessionActor* actor,
                                        const GatewayConfig& config,
                                        std::string_view explicit_tag = {});
[[nodiscard]] std::vector<std::string> path_segments(std::string_view path);
[[nodiscard]] int status_for(ErrorCode code);
[[nodiscard]] std::string code_for(ErrorCode code);
[[nodiscard]] std::string sse_session_key(const SessionActor& actor);
[[nodiscard]] std::vector<Header> cookie_header(const std::string& token);
[[nodiscard]] std::vector<Header> named_cookie_header(std::string_view name,
                                                      std::string_view value,
                                                      std::string_view max_age);
[[nodiscard]] std::vector<Header> clear_cookie_header(std::string_view name);
[[nodiscard]] std::vector<Header> clear_session_cookie_header();
[[nodiscard]] Response session_redirect(std::string location, const std::string& token,
                                        std::string_view locale, std::string_view csrf_token = {},
                                        std::vector<Header> extra = {});

[[nodiscard]] RequestContext request_context(const Request& request, bool is_state_changing,
                                            std::string_view idempotency_key = {});
[[nodiscard]] bool is_state_changing_request(const Request& request);

Task<Result<std::optional<SessionActor>>> cookie_actor(RouterState& state, const Request& request);
Task<Result<ApiAuth>> api_actor(RouterState& state, const Request& request);
[[nodiscard]] Result<void> check_csrf(const Request& request, const SessionActor& actor,
                                      const GatewayConfig& config, bool via_bearer);
[[nodiscard]] Result<void> check_origin(const Request& request, const GatewayConfig& config);

Task<Response> route_auth(RouterState& state, const Request& request);
Task<Response> route_pages(RouterState& state, const Request& request);
Task<Response> route_api(RouterState& state, const Request& request);

}  // namespace cms::gateway::detail
