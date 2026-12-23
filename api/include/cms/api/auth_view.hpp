#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include <cms/api/web.hpp>

namespace cms::api {

/// @brief The canned message the sign-in page shows above its form.
///
/// The route maps a query string flag or a completed verification to one of these; no request-supplied text
/// ever becomes page copy.
enum class SigninNotice : std::uint8_t { none, registered, verified, approval_pending };

/// @brief The localized text for @p notice, empty for `none`.
[[nodiscard]] std::string signin_notice(const Locale& locale, SigninNotice notice);

/// @brief Builds the model `signin.html` renders from.
///
/// @param locale The locale to render in.
/// @param site_name The installation's own name.
/// @param message The canned message to show above the form; empty on a first visit.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the header.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
/// @return The model. @p message is a phrase this service chose, never a value a request supplied.
[[nodiscard]] nlohmann::json signin_model(const Locale& locale, std::string_view site_name,
                                          std::string_view message,
                                          std::string_view site_tagline = {},
                                          std::string_view site_base_url = {},
                                          std::string_view site_contact_email = {});

/// @brief Builds the model `signup.html` renders from.
///
/// @param locale The locale to render in.
/// @param site_name The installation's own name.
/// @param message The canned message to show above the form; empty on a first visit.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the header.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
/// @return The model. Like the sign-in page it carries no field the request filled, so a refused signup is
/// shown a sentence and never the password that was typed.
[[nodiscard]] nlohmann::json signup_model(const Locale& locale, std::string_view site_name,
                                          std::string_view message,
                                          std::string_view site_tagline = {},
                                          std::string_view site_base_url = {},
                                          std::string_view site_contact_email = {});

enum class VerifyState : std::uint8_t { ok, pending, error };

[[nodiscard]] nlohmann::json verify_model(const Locale& locale, std::string_view site_name,
                                          VerifyState state, std::string_view message = {},
                                          std::string_view site_tagline = {},
                                          std::string_view site_base_url = {},
                                          std::string_view site_contact_email = {});

}  // namespace cms::api
