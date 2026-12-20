#pragma once

#include <memory>
#include <string_view>

#include <drogon/drogon.h>

#include <cms/api/settings_view.hpp>
#include <cms/api/web.hpp>
#include <cms/db/connection.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// @brief The response that carries the region @p group: the fragment alone, with the version it answers from.
///
/// @param store The settings the values are read from.
/// @param view The cached visible list; a secret is already redacted in it.
/// @param locale The locale the region is rendered in.
/// @param group The group the change touched.
/// @return The fragment, or a 500 carrying the one body a page route returns when it cannot serve.
///
/// One response replaces one element: nothing here renders the shell, so a repaint costs the region and
/// nothing else.
[[nodiscard]] auto settings_region_response(const SettingsStore& store, const SettingsView& view,
                                            const Locale& locale, std::string_view group)
    -> drogon::HttpResponsePtr;

/// @brief Registers `GET /settings/region`, the fragment a repaint asks for.
///
/// @param store The settings the values are read from.
/// @param database_config The pool the session and its authority are read through.
/// @param view The cached visible list; a secret is already redacted in it.
///
/// The gate is the page's: a live session holding `settings:read`. An unauthenticated request is answered 401
/// rather than redirected, because a fragment replaces an element of a page the reader is already on and a
/// redirect would put the sign-in page inside it.
auto register_settings_region_route(const std::shared_ptr<SettingsStore>& store,
                                    const std::shared_ptr<const db::connection_config>& database_config,
                                    const std::shared_ptr<const SettingsView>& view) -> void;

}  // namespace cms::api
