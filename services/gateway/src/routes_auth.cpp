#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/pages.hpp>

#include "routes_internal.hpp"

namespace cms::gateway::detail {
namespace {

Response method_not_allowed(std::string_view allow, std::string_view locale) {
  Response response = error_page_response(405, locale, "Method not allowed",
                                          "This address accepts " + std::string(allow) +
                                              " requests.");
  append_response_header(response, "Allow", std::string(allow));
  return response;
}

Response auth_backend_error(const Error& error, std::string_view locale) {
  return error_from_backend(error, locale, nullptr);
}

bool is_method(const Request& request, std::string_view method) {
  return request.method == method;
}

std::string with_query_params(const std::string& path,
                              const std::vector<std::pair<std::string, std::string>>& params) {
  std::string out = path;
  bool first = true;
  for (const auto& [name, value] : params) {
    if (value.empty()) {
      continue;
    }
    out.push_back(first ? '?' : '&');
    first = false;
    out += name;
    out.push_back('=');
    out += value;
  }
  return out;
}

}  // namespace

Task<Response> route_auth(RouterState& state, const Request& request) {
  const std::string& path = request.path;
  const std::string locale = locale_of(request, nullptr, state.config);
  state.content_language = locale;
  const std::string& raw_query = request.query_string;
  SessionActor anonymous;

  if (path == "/auth") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed("GET", locale);
    }
    co_return redirect_response(ui::localized_href("/auth/sign-in", locale));
  }

  if (path == "/auth/sign-in") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed("GET", locale);
    }
    co_return html_response(200, pages::auth_sign_in(anonymous, locale, "",
                                                     query_value(request, "next"),
                                                     query_value(request, "email"), raw_query));
  }

  if (path == "/auth/password") {
    if (!is_method(request, "POST")) {
      co_return method_not_allowed("POST", locale);
    }
    if (request.body.size() > state.config.max_form_bytes) {
      co_return error_page_response(413, locale, "Payload too large",
                                    "The sign-in request exceeds the size limit.");
    }
    if (auto origin = check_origin(request, state.config); !origin.has_value()) {
      co_return error_page_response(403, locale, "Access denied",
                                    public_error_message(origin.error()));
    }
    const std::string next = form_value(request, "next");
    const std::string email = form_value(request, "email");
    const RequestContext context = request_context(request, true);
    auto outcome = co_await state.services.auth->password_sign_in(
        email, form_value(request, "password"), context);
    if (!outcome.has_value()) {
      co_return auth_backend_error(outcome.error(), locale);
    }
    if (outcome->authenticated) {
      const std::string destination =
          next.empty() ? ui::localized_href("/tasks", locale) : safe_local_path_value(next);
      co_return session_redirect(destination, outcome->actor.session_token, locale,
                                 outcome->actor.csrf_token);
    }
    if (outcome->requires_totp) {
      auto totp_cookie = named_cookie_header(TOTP_COOKIE_NAME, url_encode(outcome->challenge_id),
                                             TOTP_MAX_AGE_SECONDS);
      if (totp_cookie.empty()) {
        co_return error_page_response(500, locale, "Request failed",
                                      "Two-factor verification could not start.");
      }
      std::vector<std::pair<std::string, std::string>> params;
      if (!next.empty()) {
        params.emplace_back("next", url_encode(safe_local_path_value(next)));
      }
      if (locale == "th") {
        params.emplace_back("lang", "th");
      }
      co_return redirect_response(with_query_params("/auth/totp", params), 303, totp_cookie);
    }
    co_return html_response(
        401, pages::auth_sign_in(anonymous, locale, "Sign-in failed.", next, email, raw_query));
  }

  if (path == "/auth/passkey") {
    if (is_method(request, "GET")) {
      co_return html_response(200, pages::auth_passkey(anonymous, locale, "",
                                                       query_value(request, "next"), raw_query));
    }
    if (!is_method(request, "POST")) {
      co_return method_not_allowed("GET, POST", locale);
    }
    if (request.body.size() > state.config.max_form_bytes) {
      co_return error_page_response(413, locale, "Payload too large",
                                    "The passkey response exceeds the size limit.");
    }
    if (auto origin = check_origin(request, state.config); !origin.has_value()) {
      co_return error_page_response(403, locale, "Access denied",
                                    public_error_message(origin.error()));
    }
    const std::string next = query_value(request, "next");
    const std::string challenge_id = percent_decode(cookie_value(request, PASSKEY_COOKIE_NAME));
    auto outcome = co_await state.services.auth->passkey_finish(
        request.body, challenge_id, request_context(request, true));
    if (!outcome.has_value()) {
      co_return auth_backend_error(outcome.error(), locale);
    }
    if (!outcome->authenticated) {
      co_return html_response(401, pages::auth_passkey(anonymous, locale,
                                                       "Passkey sign-in failed.", next, raw_query));
    }
    const std::string destination =
        next.empty() ? ui::localized_href("/tasks", locale) : safe_local_path_value(next);
    co_return session_redirect(destination, outcome->actor.session_token, locale,
                               outcome->actor.csrf_token,
                               clear_cookie_header(PASSKEY_COOKIE_NAME));
  }

  if (path == "/auth/passkey/options") {
    if (!is_method(request, "POST")) {
      co_return method_not_allowed("POST", locale);
    }
    if (request.body.size() > state.config.max_form_bytes) {
      co_return api_error_response(413, "payload_too_large", "The request exceeds the size limit.");
    }
    if (auto origin = check_origin(request, state.config); !origin.has_value()) {
      co_return api_error_response(403, "permission_denied",
                                   public_error_message(origin.error()));
    }
    std::string email = json_field(request.body, "email");
    if (email.empty()) {
      email = form_value(request, "email");
    }
    auto challenge =
        co_await state.services.auth->passkey_challenge(email, request_context(request, true));
    if (!challenge.has_value()) {
      co_return api_error_response(status_for(challenge.error().code),
                                   code_for(challenge.error().code),
                                   public_error_message(challenge.error()));
    }
    std::vector<Header> extra;
    if (!challenge->challenge_id.empty()) {
      auto cookie = named_cookie_header(PASSKEY_COOKIE_NAME, challenge->challenge_id,
                                        TOTP_MAX_AGE_SECONDS);
      if (!cookie.empty()) {
        extra.push_back(cookie.front());
      }
    }
    co_return json_response(200, "{\"options\":" + challenge->options_json + "}", extra);
  }

  if (path == "/auth/totp") {
    if (is_method(request, "GET")) {
      const std::string challenge = percent_decode(cookie_value(request, TOTP_COOKIE_NAME));
      if (challenge.empty()) {
        co_return error_page_response(400, locale, "Verification expired",
                                      "Sign in again to start two-factor verification.");
      }
      co_return html_response(200, pages::auth_totp(anonymous, locale, "",
                                                    query_value(request, "next"), raw_query));
    }
    if (!is_method(request, "POST")) {
      co_return method_not_allowed("GET, POST", locale);
    }
    if (request.body.size() > state.config.max_form_bytes) {
      co_return error_page_response(413, locale, "Payload too large",
                                    "The verification request exceeds the size limit.");
    }
    if (auto origin = check_origin(request, state.config); !origin.has_value()) {
      co_return error_page_response(403, locale, "Access denied",
                                    public_error_message(origin.error()));
    }
    const std::string challenge_id = percent_decode(cookie_value(request, TOTP_COOKIE_NAME));
    if (challenge_id.empty()) {
      co_return error_page_response(400, locale, "Verification expired",
                                    "Sign in again to start two-factor verification.");
    }
    const std::string next = form_value(request, "next");
    auto outcome = co_await state.services.auth->verify_totp(
        challenge_id, form_value(request, "code"), request_context(request, true));
    if (!outcome.has_value()) {
      co_return auth_backend_error(outcome.error(), locale);
    }
    if (!outcome->authenticated) {
      co_return html_response(401, pages::auth_totp(anonymous, locale, "Verification failed.",
                                                    next, raw_query));
    }
    const std::string destination =
        next.empty() ? ui::localized_href("/tasks", locale) : safe_local_path_value(next);
    co_return session_redirect(destination, outcome->actor.session_token, locale,
                               outcome->actor.csrf_token,
                               clear_cookie_header(TOTP_COOKIE_NAME));
  }

  if (path == "/auth/oidc") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed("GET", locale);
    }
    co_return html_response(200, pages::auth_oidc(anonymous, locale, "", raw_query));
  }

  if (path == "/auth/oidc/start") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed("GET", locale);
    }
    auto url = co_await state.services.auth->oidc_authorize_url(
        query_value(request, "provider"), request_context(request, false));
    if (!url.has_value()) {
      co_return auth_backend_error(url.error(), locale);
    }
    if (url->rfind("https://", 0) != 0) {
      co_return error_page_response(502, locale, "Bad gateway",
                                    "The identity provider address is not HTTPS.");
    }
    co_return redirect_response(*url, 303);
  }

  if (path == "/auth/oidc/callback") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed("GET", locale);
    }
    auto outcome = co_await state.services.auth->oidc_callback(
        query_value(request, "code"), query_value(request, "state"),
        request_context(request, false));
    if (!outcome.has_value()) {
      co_return auth_backend_error(outcome.error(), locale);
    }
    if (!outcome->authenticated) {
      co_return html_response(401, pages::auth_oidc(anonymous, locale, "Single sign-on failed."));
    }
    co_return session_redirect(ui::localized_href("/tasks", locale),
                               outcome->actor.session_token, locale,
                               outcome->actor.csrf_token);
  }

  if (path == "/auth/step-up") {
    if (!is_method(request, "GET") && !is_method(request, "POST")) {
      co_return method_not_allowed("GET, POST", locale);
    }
    auto actor = co_await cookie_actor(state, request);
    if (!actor.has_value()) {
      co_return auth_backend_error(actor.error(), locale);
    }
    if (!actor->has_value()) {
      std::string next_target = "/auth/step-up";
      if (locale == "th") {
        next_target += "?lang=th";
      }
      std::string location = "/auth/sign-in?next=" + url_encode(next_target);
      if (locale == "th") {
        location += "&lang=th";
      }
      co_return redirect_response(location);
    }
    const SessionActor& current = **actor;
    const std::string page_locale = locale_of(request, &current, state.config);
    state.content_language = page_locale;
    if (is_method(request, "GET")) {
      co_return html_response(200, pages::auth_step_up(current, page_locale, "",
                                                       query_value(request, "next"), raw_query));
    }
    if (request.body.size() > state.config.max_form_bytes) {
      co_return error_page_response(413, page_locale, "Payload too large",
                                    "The step-up request exceeds the size limit.", &current,
                                    raw_query);
    }
    if (auto csrf = check_csrf(request, current, state.config, false); !csrf.has_value()) {
      co_return error_page_response(403, page_locale, "Access denied",
                                    public_error_message(csrf.error()), &current, raw_query);
    }
    const std::string next = form_value(request, "next");
    auto elevated = co_await state.services.auth->step_up(
        current.session_token, form_value(request, "code"), request_context(request, true));
    if (!elevated.has_value()) {
      const int status = status_for(elevated.error().code);
      if (status == 503 || status == 500) {
        co_return error_from_backend(elevated.error(), page_locale, &current);
      }
      co_return html_response(403, pages::auth_step_up(current, page_locale,
                                                       "The code was not accepted.", next,
                                                       raw_query));
    }
    if (elevated->session_token.empty()) {
      co_return error_page_response(500, page_locale, "Session error",
                                    "The session could not be refreshed. Sign in again.",
                                    &current, raw_query);
    }
    co_return session_redirect(safe_local_path_value(next), elevated->session_token, page_locale,
                               elevated->csrf_token);
  }

  if (path == "/auth/sign-out") {
    if (!is_method(request, "POST")) {
      co_return method_not_allowed("POST", locale);
    }
    auto actor = co_await cookie_actor(state, request);
    if (!actor.has_value()) {
      co_return auth_backend_error(actor.error(), locale);
    }
    if (actor->has_value()) {
      const SessionActor& current = **actor;
      const std::string page_locale = locale_of(request, &current, state.config);
      state.content_language = page_locale;
      if (auto csrf = check_csrf(request, current, state.config, false); !csrf.has_value()) {
        co_return error_page_response(403, page_locale, "Access denied",
                                      public_error_message(csrf.error()), &current, raw_query);
      }
      auto signed_out = co_await state.services.auth->sign_out(
          current.session_token, request_context(request, true));
      if (!signed_out.has_value()) {
        co_return error_from_backend(signed_out.error(), page_locale, &current);
      }
    }
    auto headers = clear_session_cookie_header();
    headers.push_back(clear_cookie_header(TOTP_COOKIE_NAME).front());
    co_return redirect_response(ui::localized_href("/auth/sign-in", locale), 303, headers);
  }

  co_return error_page_response(404, locale, "Not found", "No such authentication route.", nullptr,
                                raw_query);
}

}  // namespace cms::gateway::detail
