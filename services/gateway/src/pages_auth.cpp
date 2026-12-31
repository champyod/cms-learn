#include "pages_common.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace cms::gateway::pages {
namespace {

using detail::heading;
using detail::safe_next;
using detail::shell_options;
using html::attr;
using html::element;
using html::void_element;
using ui::AlertTone;
using ui::Html;

Html page_with_shell(const SessionActor& actor, std::string_view locale, std::string_view title,
                     std::string_view active_nav, const Html& body,
                     std::vector<std::string> scripts = {}, std::string_view raw_query = "") {
  return ui::page_shell(
      shell_options(actor, locale, title, active_nav, std::move(scripts), raw_query), body);
}

Html error_alert(std::string_view error) {
  return error.empty() ? Html() : ui::alert(AlertTone::error, error);
}

Html hidden_input(std::string_view name, std::string_view value) {
  return void_element("input", {attr("type", "hidden"), attr("name", std::string(name)),
                                attr("value", std::string(value))});
}

Html method_link(std::string_view href, std::string_view label) {
  return element("a", {attr("href", std::string(href)), attr("class", "btn btn-ghost")},
                 {Html(label)});
}

}  // namespace

Html auth_sign_in(const SessionActor& actor, std::string_view locale, std::string_view error,
                  std::string_view next, std::string_view email_value,
                  std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  ui::InputModel email;
  email.id = "email";
  email.name = "email";
  email.label = "Email";
  email.type = "email";
  email.value = std::string(email_value);
  email.autocomplete = "username";
  email.is_required = true;

  ui::InputModel password;
  password.id = "password";
  password.name = "password";
  password.label = "Password";
  password.type = "password";
  password.autocomplete = "current-password";
  password.is_required = true;

  const std::string destination = safe_next(next);
  const std::string passkey_href = ui::localized_href(
      "/auth/passkey?next=" + url_encode(destination), locale);
  const std::string oidc_href = ui::localized_href("/auth/oidc", locale);
  Html form = element(
      "form",
      {attr("method", "post"), attr("action", ui::localized_href("/auth/password", locale)),
       attr("class", "mt-6")},
      {error_alert(error), hidden_input("next", destination), ui::form_input(email),
       ui::form_input(password), ui::button("Sign in with password")});
  Html others = element(
      "section", {attr("class", "mt-8 border-t border-base-300 pt-6")},
      {element("h2", {attr("class", "text-lg")}, {Html("Other sign-in methods")}),
       element("div", {attr("class", "mt-3 flex flex-wrap gap-3")},
               {method_link(passkey_href, "Sign in with a passkey"),
                method_link(oidc_href, "School single sign-on")})});
  Html body = heading(text.sign_in_title);
  body += form;
  body += others;
  return page_with_shell(actor, locale, text.sign_in_title, "", body, {}, raw_query);
}

Html auth_passkey(const SessionActor& actor, std::string_view locale, std::string_view error,
                  std::string_view next, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  ui::InputModel email;
  email.id = "passkey-email";
  email.name = "email";
  email.label = "Email";
  email.type = "email";
  email.autocomplete = "username webauthn";
  email.help = "Required only when your account has more than one passkey.";
  std::vector<html::Attribute> button_attrs{
      attr("type", "button"), attr("class", "btn btn-primary"), attr("data-passkey", "true"),
      attr("data-options-url", ui::localized_href("/auth/passkey/options", locale)),
      attr("data-finish-url", ui::localized_href("/auth/passkey", locale))};
  if (!next.empty()) {
    button_attrs.push_back(attr("data-next", safe_next(next)));
  }
  Html form = element(
      "div", {attr("class", "mt-6")},
      {error_alert(error), ui::form_input(email), element("button", button_attrs, {Html("Use passkey")}),
       element("p", {attr("id", "passkey-error"), attr("class", "text-sm text-error"),
                     attr("role", "alert")},
               {}),
       element("p", {attr("class", "mt-3 text-sm")},
               {Html("A passkey uses your device screen lock. It never leaves your device.")})});
  Html body = heading(text.passkey_title);
  body += form;
  body += element(
      "p", {attr("class", "mt-6")},
      {element("a",
               {attr("href", ui::localized_href("/auth/sign-in", locale)),
                attr("class", "link link-hover")},
               {Html("Use a password instead")})});
  return page_with_shell(actor, locale, text.passkey_title, "", body, {"/static/auth.js"},
                         raw_query);
}

Html auth_totp(const SessionActor& actor, std::string_view locale, std::string_view error,
               std::string_view next, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  ui::InputModel code;
  code.id = "code";
  code.name = "code";
  code.label = "Six-digit authenticator code";
  code.type = "text";
  code.autocomplete = "one-time-code";
  code.inputmode = "numeric";
  code.pattern = "[0-9]*";
  code.maxlength = 6;
  code.is_required = true;
  code.error = std::string(error);

  Html form = element(
      "form",
      {attr("method", "post"), attr("action", ui::localized_href("/auth/totp", locale)),
       attr("class", "mt-6")},
      {hidden_input("next", safe_next(next)), ui::form_input(code), ui::button("Verify code")});
  Html body = heading(text.two_factor_title);
  body += form;
  return page_with_shell(actor, locale, text.two_factor_title, "", body, {}, raw_query);
}

Html auth_oidc(const SessionActor& actor, std::string_view locale, std::string_view error,
               std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.school_sso_title);
  body += error_alert(error);
  body += ui::paragraph(
      "Sign in with your school identity provider. Only verified school accounts link automatically.");
  body += element(
      "p", {attr("class", "mt-6")},
      {element("a",
               {attr("href", ui::localized_href("/auth/oidc/start?provider=school", locale)),
                attr("class", "btn btn-primary")},
               {Html("Continue with school SSO")})});
  body += element(
      "p", {attr("class", "mt-6")},
      {element("a",
               {attr("href", ui::localized_href("/auth/sign-in", locale)),
                attr("class", "link link-hover")},
               {Html("Use a password instead")})});
  return page_with_shell(actor, locale, text.school_sso_title, "", body, {}, raw_query);
}

Html auth_step_up(const SessionActor& actor, std::string_view locale, std::string_view error,
                  std::string_view next, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  ui::InputModel code;
  code.id = "code";
  code.name = "code";
  code.label = "Authenticator code";
  code.type = "text";
  code.autocomplete = "one-time-code";
  code.inputmode = "numeric";
  code.pattern = "[0-9]*";
  code.maxlength = 6;
  code.is_required = true;
  code.error = std::string(error);

  Html form = element(
      "form",
      {attr("method", "post"), attr("action", ui::localized_href("/auth/step-up", locale)),
       attr("class", "mt-6")},
      {hidden_input("csrf_token", actor.csrf_token), hidden_input("next", safe_next(next)),
       ui::form_input(code), ui::button("Confirm step-up")});
  Html body = heading("Confirm admin access");
  body += ui::paragraph("Admin actions need a fresh authenticator code for this session.");
  body += form;
  return page_with_shell(actor, locale, text.admin_step_up_title, "", body, {}, raw_query);
}

}  // namespace cms::gateway::pages
