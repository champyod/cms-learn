#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <cms/api/settings_view.hpp>
#include <cms/api/web.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// @brief The installation's own name, as the settings row publishes it.
///
/// @return The stored `site.name`, or an empty string when the row is absent, because a heading with no name
/// is still a page.
[[nodiscard]] std::string site_name_of(const SettingsStore& store);

/// @brief The installation's own tagline, as the settings row publishes it.
///
/// @return The stored `site.tagline`, or an empty string when the row is absent: an empty tagline renders no
/// element in the header rather than a placeholder nobody wrote.
[[nodiscard]] std::string site_tagline_of(const SettingsStore& store);

/// @brief The site's public base URL, as the settings row publishes it.
///
/// @return The stored `site.base_url`, or an empty string when the row is absent: an empty value renders no
/// canonical link rather than a guessed origin.
[[nodiscard]] std::string site_base_url_of(const SettingsStore& store);

/// @brief The address the footer shows as the site's contact, as the settings row publishes it.
///
/// @return The stored `site.contact_email`, or an empty string when the row is absent: an empty value
/// renders no contact link rather than a guessed address.
[[nodiscard]] std::string site_contact_email_of(const SettingsStore& store);

/// @brief The locale a request that named none is rendered in.
///
/// @return The stored `site.locale_default`, or an empty string when the row is absent.
[[nodiscard]] std::string site_locale_default_of(const SettingsStore& store);

/// @brief The locale tags the site declares it serves.
///
/// @return The stored `site.locales` comma-separated list, or the declared default when the row is absent.
[[nodiscard]] std::string site_locales_of(const SettingsStore& store);

/// @brief The site's retention sentence: the stored `site.retention_notice`, or the declared default.
///
/// The page that holds the rule and the notice beside the signup form both read this one value, so they say
/// the same thing; a school replaces it once, in its own voice, without a rebuild.
[[nodiscard]] std::string retention_notice_of(const SettingsStore& store);

/// @brief Builds the model `settings.html` renders from.
///
/// @param locale The locale to render in.
/// @param site_name The installation's own name.
/// @param settings The visible settings, already redacted by `visible_settings`.
/// @param requested_group The group the query asked for; the first group when it names none or an unknown one.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the shell.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
/// @return The model for one group. A secret's value is replaced with an empty string here as well as being
/// redacted upstream, so a template that lost its tier branch still could not render one.
///
/// A setting's label is its key: the generated catalogue carries no description field, and inventing prose
/// would put words on the admin page that no source in this repository authored.
[[nodiscard]] nlohmann::json settings_model(const Locale& locale, std::string_view site_name,
                                            const std::vector<VisibleSetting>& settings,
                                            std::string_view requested_group,
                                            std::string_view site_tagline = {},
                                            std::string_view site_base_url = {},
                                            std::string_view site_contact_email = {});

/// @brief One setting as the field the admin surface renders.
/// @param setting A visible setting, already redacted by `visible_settings`.
/// @param locale The locale to render the labels and effect in.
/// @return The field's model. A secret's value is replaced with the sealed mark here as well as being redacted
/// upstream, so a template that lost its tier branch still could not render one.
///
/// The page and its region fragment are two surfaces over one field shape: built twice from two places, a
/// field could state one thing on the page and another in the repaint.
[[nodiscard]] nlohmann::json setting_field(const VisibleSetting& setting, const Locale& locale);

/// @brief The hint a secret field carries: that a stored value is sealed, and that an empty answer keeps it.
[[nodiscard]] std::string secret_hint_label(const Locale& locale);

}  // namespace cms::api
