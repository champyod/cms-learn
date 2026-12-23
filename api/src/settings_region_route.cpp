#include <cms/api/settings_region_route.hpp>

#include <cms/api/authorize.hpp>
#include <cms/api/http.hpp>
#include <cms/api/route_text.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/settings_region.hpp>
#include <cms/api/settings_route.hpp>
#include <cms/capability.hpp>

namespace cms::api {
namespace {

/// The version a repaint answered from, so a fragment that arrived late can be told from a current one.
constexpr std::string_view VERSION_HEADER = "x-cms-settings-version";

}  // namespace

auto settings_region_response(const SettingsStore& store, const SettingsView& view,
                              const Locale& locale, std::string_view group)
    -> drogon::HttpResponsePtr {
  const auto region = settings_region(store, view, locale, group);
  if (!region) {
    return text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError);
  }
  auto response = html_response(region->markup);
  response->addHeader(std::string{VERSION_HEADER}, std::to_string(region->version));
  response->addHeader("cache-control", "no-store");
  return response;
}

auto register_settings_region_route(const std::shared_ptr<SettingsStore>& store,
                                    const std::shared_ptr<const db::connection_config>& database_config,
                                    const std::shared_ptr<const SettingsView>& view) -> void {
  drogon::app().registerHandler(
      "/settings/region",
      [store, database_config, view](
          const drogon::HttpRequestPtr& request,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto database = db::connection{database_config};
        const auto principal = account_of_session(database, request->getCookie("cms_session"));
        if (!principal) {
          callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        if (principal->empty()) {
          callback(text_response("no live session; sign in before reading settings\n",
                                 drogon::k401Unauthorized));
          return;
        }
        const auto permitted =
            authorize(database, principal->kind, principal->id, Capability::settings_read);
        if (!permitted) {
          if (permitted.error().code != ErrorCode::permission_denied) {
            callback(text_response(std::string{INTERNAL_ERROR_BODY},
                                   drogon::k500InternalServerError));
          } else {
            callback(text_response(permitted.error().message, drogon::k403Forbidden));
          }
          return;
        }
        const auto locale = choose_locale(request->getParameter("lang"),
                                          request->getHeader("accept-language"),
                                          site_locale_default_of(*store),
                                          site_locales_of(*store));
        callback(settings_region_response(*store, *view, locale, request->getParameter("group")));
      },
      {drogon::Get});
}

}  // namespace cms::api
