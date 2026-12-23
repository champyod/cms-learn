#include <cms/api/auth_view.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/web.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace {

auto template_root() -> std::string { return CMS_TEMPLATE_DIR; }

auto contains(const std::string& haystack, std::string_view needle) -> bool {
  return haystack.find(needle) != std::string::npos;
}

/// The one `<input>` tag that carries @p needle, so a test asserts about the field this page renders rather
/// than about every value attribute on the page.
auto tag_of(const std::string& page, std::string_view needle) -> std::string {
  const auto at = page.find(needle);
  if (at == std::string::npos) {
    return {};
  }
  const auto start = page.rfind('<', at);
  const auto end = page.find('>', at);
  if (start == std::string::npos || end == std::string::npos) {
    return {};
  }
  return page.substr(start, end - start + 1);
}

auto render(std::string_view template_name, const nlohmann::json& model)
    -> cms::Result<std::string> {
  return cms::api::render_page(template_root(), template_name, model);
}

auto sample_settings() -> std::vector<cms::api::VisibleSetting> {
  return {
      {.key = "site.name", .kind = "text", .tier = "public", .value = "CMS Learn", .reload = "hot"},
      // Catalogued and read by nothing, so the page must not offer it (ADR 0054 §6).
      {.key = "site.announcement", .kind = "text", .tier = "public", .value = "", .reload = "hot"},
      {.key = "mail.host", .kind = "text", .tier = "operator", .value = "smtp.example.org", .reload = "hot"},
      {.key = "mail.password", .kind = "text", .tier = "secret", .value = "<redacted>", .reload = "restart"},
  };
}

/// The model the signup route builds: the form, the schools it offers, and the retention notice. The route adds
/// these after signup_model, and inja refuses a page whose keys are missing, so a test that renders the page
/// supplies what the route supplies.
auto signup_page_model(const cms::api::Locale& locale) -> nlohmann::json {
  auto model = cms::api::signup_model(locale, "CMS Learn", "");
  model["organisations"] = nlohmann::json::array();
  model["organisation_label"] = "School";
  model["no_organisation_label"] = "None of these";
  model["retention_notice"] = "kept while the account exists, deleted with it, on request at any time";
  model["has_retention_notice"] = true;
  model["retention_href"] = "/policy";
  model["retention_link_label"] = "Privacy policy";
  return model;
}

}  // namespace

TEST_CASE("a request that names no language uses the configured site default", "[web][unit]") {
  CHECK(cms::api::choose_locale("", "", "en").code == "en");
  CHECK(cms::api::choose_locale("", "", "th").code == "th");
}

TEST_CASE("an explicit language wins over the configured site default", "[web][unit]") {
  CHECK(cms::api::choose_locale("", "th-TH,en;q=0.8", "en").code == "th");
  CHECK(cms::api::choose_locale("en", "th", "th").code == "en");
}

TEST_CASE("the Accept-Language list is read in order and the first declared tag wins", "[web][unit]") {
  CHECK(cms::api::choose_locale("", "fr-FR,th;q=0.8", "en", "en,th").code == "th");
  CHECK(cms::api::choose_locale("", "fr-FR,en;q=0.8", "th", "en,th").code == "en");
  CHECK(cms::api::choose_locale("", "", "fr", "en,th").code == "en");
  CHECK(cms::api::choose_locale("", "", "fr", "th,de").code == "th");
}

TEST_CASE("the language switch names the other language", "[web][unit]") {
  const auto thai_page = render(
      "signin.html",
      cms::api::signin_model(cms::api::Locale{.code = "th", .other = "en"}, "CMS Learn", ""));
  REQUIRE(thai_page.has_value());
  CHECK(contains(*thai_page, "href=\"?lang=en\" hrefLang=\"en\">English</a>"));

  const auto swap = cms::api::choose_locale("th", "", "en", "en,th");
  CHECK(swap.code == "th");
  const auto swapped_page =
      render("signin.html", cms::api::signin_model(swap, "CMS Learn", ""));
  REQUIRE(swapped_page.has_value());
  CHECK(contains(*swapped_page, "href=\"?lang=en\" hrefLang=\"en\">English</a>"));

  const auto english_page = render(
      "signin.html",
      cms::api::signin_model(cms::api::Locale{.code = "en", .other = "th"}, "CMS Learn", ""));
  REQUIRE(english_page.has_value());
  CHECK(contains(*english_page, "href=\"?lang=th\" hrefLang=\"th\">Thai</a>"));
}

TEST_CASE("only declared locales are served and an unlisted preference falls back to the default", "[web][unit]") {
  const auto declared = std::string_view{"en,th,ja"};
  const auto fallback = cms::api::choose_locale("", "", "ja", declared);
  CHECK(fallback.code == "ja");
  CHECK(fallback.other == "en");
  CHECK(cms::api::choose_locale("", "ja-JP", "ja", declared).code == "ja");
  CHECK(cms::api::choose_locale("", "fr", "ja", declared).code == "ja");
  CHECK(cms::api::choose_locale("en-US", "", "th", "en,th").code == "en");
}

TEST_CASE("a non-Thai locale renders the English base copy", "[web][unit]") {
  const auto locale = cms::api::choose_locale("", "", "ja", "en,th,ja");
  const auto page = render("signin.html", cms::api::signin_model(locale, "CMS Learn", ""));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "<html lang=\"ja\""));
  CHECK(contains(*page, "Sign in"));
  CHECK_FALSE(contains(*page, "เข้าสู่ระบบ"));
}

TEST_CASE("a label is chosen from the dictionary entry for the locale", "[web][unit]") {
  CHECK(cms::api::label(cms::api::Locale{.code = "ja", .other = "en"}, "Base", {{"th", "ไทย"}}) ==
        "Base");
  CHECK(cms::api::label(cms::api::Locale{.code = "th", .other = "en"}, "Base", {{"th", "ไทย"}}) ==
        "ไทย");
}

TEST_CASE("the footer links the site's contact address only when one is set", "[web][unit]") {
  const auto locale = cms::api::choose_locale("en", "");
  const auto shown = render(
      "signin.html",
      cms::api::signin_model(locale, "CMS Learn", "", "", "", "school@example.org"));
  REQUIRE(shown.has_value());
  CHECK(contains(*shown, "href=\"mailto:school@example.org\""));
  CHECK(contains(*shown, ">school@example.org</a>"));

  const auto hidden = render("signin.html", cms::api::signin_model(locale, "CMS Learn", ""));
  REQUIRE(hidden.has_value());
  CHECK_FALSE(contains(*hidden, "mailto:"));
}

TEST_CASE("a contact address carrying markup reaches the page as text, never as script", "[web][unit]") {
  const auto page = render(
      "signin.html",
      cms::api::signin_model(cms::api::choose_locale("en", ""), "CMS Learn", "", "", "",
                             "<script>contact(1)</script>"));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "&lt;script&gt;contact(1)&lt;/script&gt;"));
  CHECK_FALSE(contains(*page, "<script>contact(1)</script>"));
}

TEST_CASE("the sign-in form carries neither a password nor an email value", "[web][unit]") {
  const auto page = render("signin.html", cms::api::signin_model(cms::api::choose_locale("th", ""),
                                                                 "CMS Learn", ""));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "<html lang=\"th\" data-theme=\"cms\">"));
  CHECK(contains(*page, "เข้าสู่ระบบ"));

  const auto password = tag_of(*page, "name=\"password\"");
  REQUIRE_FALSE(password.empty());
  CHECK(contains(password, "type=\"password\""));
  CHECK_FALSE(contains(password, "value="));

  const auto email = tag_of(*page, "name=\"email\"");
  REQUIRE_FALSE(email.empty());
  CHECK_FALSE(contains(email, "value="));
}

TEST_CASE("a page renders the stored site name in its title and header", "[web][unit]") {
  const auto page = render("signin.html",
                           cms::api::signin_model(cms::api::choose_locale("en", ""),
                                                  "Example Academy", ""));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "<title>Example Academy</title>"));
  CHECK(contains(*page, ">Example Academy</a>"));
  CHECK_FALSE(contains(*page, "<title>CMS Learn</title>"));
}

TEST_CASE("a site name carrying markup reaches the page as text, never as script", "[web][unit]") {
  const auto page = render("signin.html",
                           cms::api::signin_model(cms::api::choose_locale("en", ""),
                                                  "<script>alert(1)</script>", ""));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "&lt;script&gt;alert(1)&lt;/script&gt;"));
  CHECK_FALSE(contains(*page, "<script>alert(1)</script>"));
}

TEST_CASE("a site tagline renders under the brand only when it is non-empty", "[web][unit]") {
  const auto locale = cms::api::choose_locale("en", "");
  const auto shown = render(
      "signin.html",
      cms::api::signin_model(locale, "CMS Learn", "", "Learn competitive programming"));
  REQUIRE(shown.has_value());
  CHECK(contains(*shown, "Learn competitive programming"));

  const auto hidden = render("signin.html", cms::api::signin_model(locale, "CMS Learn", ""));
  REQUIRE(hidden.has_value());
  CHECK_FALSE(contains(*hidden, "Learn competitive programming"));
}

TEST_CASE("a site tagline carrying markup reaches the page as text, never as script", "[web][unit]") {
  const auto page = render(
      "signin.html",
      cms::api::signin_model(cms::api::choose_locale("en", ""), "CMS Learn", "",
                             "<script>tag(1)</script>"));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "&lt;script&gt;tag(1)&lt;/script&gt;"));
  CHECK_FALSE(contains(*page, "<script>tag(1)</script>"));
}

TEST_CASE("a page carries the canonical link only when the site base URL is set", "[web][unit]") {
  const auto locale = cms::api::choose_locale("en", "");
  const auto shown = render("signin.html", cms::api::signin_model(locale, "CMS Learn", "", "", "https://school.example"));
  REQUIRE(shown.has_value());
  CHECK(contains(*shown, "rel=\"canonical\" href=\"https://school.example/signin\""));

  const auto hidden = render("signin.html", cms::api::signin_model(locale, "CMS Learn", ""));
  REQUIRE(hidden.has_value());
  CHECK_FALSE(contains(*hidden, "rel=\"canonical\""));
}

TEST_CASE("the sign-up form carries no password value", "[web][unit]") {
  const auto page = render("signup.html", signup_page_model(cms::api::choose_locale("en", "")));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "<html lang=\"en\" data-theme=\"cms\">"));
  CHECK(contains(*page, "Sign up"));
  CHECK(contains(*page, "Privacy policy"));
  CHECK(contains(*page, "href=\"/policy\""));

  const auto password = tag_of(*page, "name=\"password\"");
  REQUIRE_FALSE(password.empty());
  CHECK(contains(password, "type=\"password\""));
  CHECK_FALSE(contains(password, "value="));
}

TEST_CASE("the sign-in notice is a canned phrase in the page's own language", "[web][unit]") {
  const auto thai = cms::api::choose_locale("th", "");
  const auto english = cms::api::choose_locale("en", "");

  CHECK(cms::api::signin_notice(thai, cms::api::SigninNotice::none).empty());
  CHECK(contains(cms::api::signin_notice(thai, cms::api::SigninNotice::approval_pending), "ผู้ดูแล"));
  CHECK(contains(cms::api::signin_notice(english, cms::api::SigninNotice::approval_pending),
                 "approve"));
}

TEST_CASE("the settings model renders one group and marks every secret value sealed", "[web][unit]") {
  const auto locale = cms::api::choose_locale("th", "");
  const auto model = cms::api::settings_model(locale, "CMS Learn", sample_settings(), "");
  CHECK(model["active_group"] == "site");
  REQUIRE(model["groups"].size() == 2);
  CHECK(model["groups"][0]["key"] == "site");
  CHECK(model["groups"][1]["key"] == "mail");
  // Only the offered ones: site.announcement is catalogued and unread, so it is not in this group.
  REQUIRE(model["settings"].size() == 1);
  CHECK(model["settings"][0]["key"] == "site.name");

  const auto mail = cms::api::settings_model(locale, "CMS Learn", sample_settings(), "mail");
  CHECK(mail["active_group"] == "mail");
  REQUIRE(mail["settings"].size() == 2);
  CHECK(mail["settings"][0]["key"] == "mail.host");
  CHECK(mail["settings"][1]["tier"] == "secret");
  // A secret is write-only: the page says it is stored and sealed, and the value itself never arrives here.
  CHECK(mail["settings"][1]["value"] == "sealed");
}

TEST_CASE("the settings model offers only what a service reads, and states what a change costs", "[web][unit]") {
  const auto locale = cms::api::choose_locale("en", "");
  const auto model = cms::api::settings_model(locale, "CMS Learn", sample_settings(), "site");
  // site.name is read by the page itself; site.announcement is catalogued and read by nothing, so it is not offered (ADR 0054 §6).
  REQUIRE(model["settings"].size() == 1);
  CHECK(model["settings"][0]["key"] == "site.name");
  CHECK(model["settings"][0]["scope"] == "site");
  CHECK(model["settings"][0]["permission"] == "settings:write");
  CHECK(model["settings"][0]["effect"] == "takes effect immediately");
  CHECK(model["settings"][0]["sealed"] == false);
  CHECK(model["counts"]["catalogued"] == 4);
  CHECK(model["counts"]["offered"] == 3);

  const auto mail = cms::api::settings_model(locale, "CMS Learn", sample_settings(), "mail");
  REQUIRE(mail["settings"].size() == 2);
  CHECK(mail["settings"][1]["sealed"] == true);
  CHECK(mail["settings"][1]["scope"] == "mail");
  CHECK(mail["settings"][1]["permission"] == "settings:secret_write");
  CHECK(mail["settings"][1]["effect"] == "takes effect after the api service restarts; the running service keeps the old value until then");
}

TEST_CASE("an unknown group falls back to the first group", "[web][unit]") {
  const auto model = cms::api::settings_model(cms::api::choose_locale("en", ""), "CMS Learn",
                                              sample_settings(), "nope");
  CHECK(model["active_group"] == "site");
}

TEST_CASE("the maintenance page escapes the operator's message", "[web][unit]") {
  const auto page = render(
      "maintenance.html",
      cms::api::maintenance_model(cms::api::choose_locale("en", ""), "Example Academy",
                                  "<script>m(1)</script>"));
  REQUIRE(page.has_value());
  CHECK(contains(*page, "<html lang=\"en\""));
  CHECK(contains(*page, "Example Academy"));
  CHECK(contains(*page, "Under maintenance"));
  CHECK(contains(*page, "&lt;script&gt;m(1)&lt;/script&gt;"));
  CHECK_FALSE(contains(*page, "<script>m(1)</script>"));
}

TEST_CASE("the settings page renders a secret as an empty password field", "[web][unit]") {
  const auto mail = cms::api::settings_model(cms::api::choose_locale("en", ""), "CMS Learn",
                                             sample_settings(), "mail");
  const auto page = render("settings.html", mail);
  REQUIRE(page.has_value());
  CHECK(contains(*page, "smtp.example.org"));

  const auto password = tag_of(*page, "name=\"mail.password\"");
  REQUIRE_FALSE(password.empty());
  CHECK(contains(password, "type=\"password\""));
  CHECK_FALSE(contains(password, "value="));
  CHECK_FALSE(contains(*page, "<redacted>"));
}
