#include <cms/api/auth_routes.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <drogon/drogon.h>

#include <cms/api/accounts.hpp>
#include <cms/api/actor.hpp>
#include <cms/api/auth.hpp>
#include <cms/api/auth_view.hpp>
#include <cms/api/form_body.hpp>
#include <cms/api/http.hpp>
#include <cms/api/route_text.hpp>
#include <cms/api/settings_defaults.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/web.hpp>
#include <cms/db/tables.hpp>

namespace cms::api {
namespace {

constexpr std::string_view SESSION_COOKIE = "cms_session";
constexpr std::string_view ENABLED_FLAG = "1";
constexpr std::string_view HTTPS = "https";
constexpr std::string_view PROXY_TLS_MODE = "proxy";
constexpr std::string_view FORWARDED_PROTO_HEADER = "x-forwarded-proto";
constexpr std::string_view SIGN_IN_PATH = "/signin";
constexpr std::string_view HOME_PATH = "/";
constexpr std::int64_t SECONDS_PER_HOUR = 60 * 60;
constexpr std::string_view LEARNER_KIND = "learner";
constexpr std::string_view INVOKED_BY = "api";

/// Secure follows the connection the request arrived on: a direct TLS socket says so itself, and behind the
/// proxy the forwarded protocol does. Without TLS the flag stays off, so a local development login still works.
auto is_secure_request(const drogon::HttpRequestPtr& request, std::string_view tls_mode) -> bool {
  if (request->isOnSecureConnection()) {
    return true;
  }
  return tls_mode == PROXY_TLS_MODE && request->getHeader(std::string{FORWARDED_PROTO_HEADER}) == HTTPS;
}

/// The flags the sign-in page understands. Only these three canned notices exist, so nothing from a query
/// string can become page copy.
auto requested_notice(const drogon::HttpRequestPtr& request) -> SigninNotice {
  const auto verified = request->getParameter("verified");
  if (verified == "active") {
    return SigninNotice::verified;
  }
  if (verified == "pending") {
    return SigninNotice::approval_pending;
  }
  if (request->getParameter("registered") == ENABLED_FLAG) {
    return SigninNotice::registered;
  }
  return SigninNotice::none;
}

auto render_signin(const std::string& template_root, const Locale& locale,
                   std::string_view site_name, std::string_view site_tagline,
                   std::string_view site_base_url, std::string_view site_contact_email,
                   std::string_view message, drogon::HttpStatusCode status)
    -> drogon::HttpResponsePtr {
  const auto page = render_page(
      template_root, "signin.html",
      signin_model(locale, site_name, message, site_tagline, site_base_url, site_contact_email));
  if (!page) {
    return text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError);
  }
  return html_response(*page, status);
}

/// The schools the administrator has added, as the select renders them: one {id, name} per row. A learner
/// who belongs to none picks the empty option, which is the external case.
auto organisations_model(db::connection& database) -> nlohmann::json {
  auto rows = nlohmann::json::array();
  for (const auto& row :
       database(sqlpp::select(sqlpp::all_of(db::organisations))
                    .from(db::organisations)
                    .order_by(db::organisations.name.asc()))) {
    rows.push_back(nlohmann::json{{"id", std::string{row.id}}, {"name", std::string{row.name}}});
  }
  return rows;
}

auto render_signup(const std::string& template_root, const Locale& locale,
                   std::string_view site_name, std::string_view site_tagline,
                   std::string_view site_base_url, std::string_view site_contact_email,
                   std::string_view message, std::string_view retention_notice,
                   const nlohmann::json& organisations, drogon::HttpStatusCode status)
    -> drogon::HttpResponsePtr {
  auto model =
      signup_model(locale, site_name, message, site_tagline, site_base_url, site_contact_email);
  model["organisations"] = organisations;
  model["organisation_label"] = label(locale, "School", {{"th", "โรงเรียน"}});
  model["no_organisation_label"] = label(locale, "None of these", {{"th", "ไม่ใช่โรงเรียนในรายการ"}});
  model["retention_notice"] = std::string{retention_notice};
  model["has_retention_notice"] = !retention_notice.empty();
  model["retention_href"] = std::string{POLICY_PATH};
  model["retention_link_label"] = label(locale, "Privacy policy", {{"th", "นโยบายความเป็นส่วนตัว"}});
  const auto page = render_page(template_root, "signup.html", model);
  if (!page) {
    return text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError);
  }
  return html_response(*page, status);
}

auto render_verify(const std::string& template_root, const Locale& locale,
                   std::string_view site_name, std::string_view site_tagline,
                   std::string_view site_base_url, std::string_view site_contact_email,
                   VerifyState state, std::string_view message, drogon::HttpStatusCode status)
    -> drogon::HttpResponsePtr {
  const auto page =
      render_page(template_root, "verify.html",
                  verify_model(locale, site_name, state, message, site_tagline, site_base_url,
                               site_contact_email));
  if (!page) {
    return text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError);
  }
  return html_response(*page, status);
}

auto session_cookie(std::string_view session_id, int max_age_seconds, bool is_secure)
    -> drogon::Cookie {
  auto cookie = drogon::Cookie{std::string{SESSION_COOKIE}, std::string{session_id}};
  cookie.setPath("/");
  cookie.setHttpOnly(true);
  cookie.setSameSite(drogon::Cookie::SameSite::kLax);
  cookie.setSecure(is_secure);
  if (max_age_seconds > 0) {
    cookie.setMaxAge(max_age_seconds);
  }
  return cookie;
}

/// An expired cookie, so the browser drops it even when the response that revokes the row never arrives.
auto expired_cookie(bool is_secure) -> drogon::Cookie {
  auto cookie = drogon::Cookie{std::string{SESSION_COOKIE}, ""};
  cookie.setPath("/");
  cookie.setHttpOnly(true);
  cookie.setSameSite(drogon::Cookie::SameSite::kLax);
  cookie.setSecure(is_secure);
  cookie.setMaxAge(0);
  cookie.setExpiresDate(trantor::Date{0});
  return cookie;
}

/// Session lifetime, from the same declared setting the rest of the service reads. A non-positive value is a
/// configuration fault and refuses the sign-in rather than creating a session that expires immediately.
auto session_seconds(const SettingsSnapshot& settings) -> std::int64_t {
  const auto hours = setting_int(settings, "identity.session_absolute_hours");
  return hours > 0 ? hours * SECONDS_PER_HOUR : 0;
}

}  // namespace

auto register_auth_routes(const std::shared_ptr<SettingsStore>& store,
                          const std::shared_ptr<const db::connection_config>& database_config,
                          std::string_view template_root, std::string_view tls_mode) -> void {
  auto& app = drogon::app();

  app.registerHandler(
      "/signin",
      [store, template_root = std::string{template_root}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        callback(render_signin(template_root, locale, site_name_of(*store),
                               site_tagline_of(*store), site_base_url_of(*store),
                               site_contact_email_of(*store),
                               signin_notice(locale, requested_notice(request)), drogon::k200OK));
      },
      {drogon::Get});

  app.registerHandler(
      "/signin",
      [store, database_config, template_root = std::string{template_root},
       tls_mode = std::string{tls_mode}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto database = db::connection{database_config};
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        const auto principal = authenticate(database, form_field(request->body(), "identifier"),
                                            form_field(request->body(), "password"));
        if (!principal) {
          const auto status = principal.error().code == ErrorCode::permission_denied
                                  ? drogon::k403Forbidden
                                  : drogon::k500InternalServerError;
          callback(render_signin(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), principal.error().message, status));
          return;
        }

        const auto settings = store->load();
        const auto seconds = settings == nullptr ? std::int64_t{0} : session_seconds(*settings);
        if (seconds <= 0) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        const auto session = create_session(database, principal->kind, principal->id, seconds);
        if (!session) {
          callback(render_signin(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), session.error().message,
                                 drogon::k403Forbidden));
          return;
        }

        auto response = redirect(HOME_PATH);
        response->addCookie(session_cookie(*session, static_cast<int>(seconds),
                                           is_secure_request(request, tls_mode)));
        callback(response);
      },
      {drogon::Post});

  app.registerHandler(
      "/signup",
      [store, database_config, template_root = std::string{template_root}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        auto database = db::connection{database_config};
        const auto organisations = organisations_model(database);
        callback(
            render_signup(template_root, locale, site_name_of(*store), site_tagline_of(*store),
                          site_base_url_of(*store), site_contact_email_of(*store), "",
                          retention_notice_of(*store), organisations, drogon::k200OK));
      },
      {drogon::Get});

  app.registerHandler(
      "/signup",
      [store, database_config, template_root = std::string{template_root}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto database = db::connection{database_config};
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        const auto settings = store->load();
        if (settings == nullptr) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        const auto password = form_field(request->body(), "password");
        const auto valid = validate_password(*settings, password);
        const auto organisations = organisations_model(database);
        if (!valid) {
          callback(render_signup(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), valid.error().message,
                                 retention_notice_of(*store), organisations, drogon::k400BadRequest));
          return;
        }
        const auto signup = sign_up(database, *settings, form_field(request->body(), "email"),
                                    form_field(request->body(), "handle"),
                                    form_field(request->body(), "organisation_id"));
        if (!signup) {
          const auto status = signup.error().code == ErrorCode::permission_denied
                                  ? drogon::k403Forbidden
                                  : drogon::k400BadRequest;
          callback(render_signup(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), signup.error().message,
                                 retention_notice_of(*store), organisations, status));
          return;
        }
        const auto stored =
            set_password(database, *settings, signup->principal_id, password,
                         Actor{.kind = std::string{LEARNER_KIND},
                               .id = signup->principal_id},
                         INVOKED_BY);
        if (!stored) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        callback(redirect(std::string{SIGN_IN_PATH} + "?registered=" + std::string{ENABLED_FLAG}));
      },
      {drogon::Post});

  app.registerHandler(
      "/verify",
      [database_config, store, template_root = std::string{template_root}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        const auto token = request->getParameter("token");
        if (token.empty()) {
          callback(render_verify(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), VerifyState::error,
                                 "the verification link carries no token", drogon::k400BadRequest));
          return;
        }
        const auto settings = store->load();
        if (settings == nullptr) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        auto database = db::connection{database_config};
        const auto verified = verify_email(database, *settings, token);
        if (!verified) {
          callback(render_verify(template_root, locale, site_name_of(*store),
                                 site_tagline_of(*store), site_base_url_of(*store),
                                 site_contact_email_of(*store), VerifyState::error,
                                 verified.error().message, drogon::k400BadRequest));
          return;
        }
        callback(render_verify(template_root, locale, site_name_of(*store),
                               site_tagline_of(*store), site_base_url_of(*store),
                               site_contact_email_of(*store),
                               *verified ? VerifyState::ok : VerifyState::pending, {},
                               drogon::k200OK));
      },
      {drogon::Get});

  app.registerHandler(
      "/signout",
      [database_config, tls_mode = std::string{tls_mode}](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto database = db::connection{database_config};
        const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
        const auto ended = end_session(database, session_id);
        if (!ended) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        auto response = redirect(HOME_PATH);
        response->addCookie(expired_cookie(is_secure_request(request, tls_mode)));
        callback(response);
      },
      {drogon::Post});
}

}  // namespace cms::api
