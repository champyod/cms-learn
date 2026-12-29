#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <cms/api/actor.hpp>
#include <cms/api/settings_view.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>

namespace cms::api {

/// @brief One change an operator asked for.
struct SettingChange {
  std::string key;
  std::string value;
};

/// @brief Whether @p value can be stored for a setting of @p kind.
///
/// The table enforces the same rule; this says which key broke it. Shared with the plan path so a value
/// is refused at planning time with the message the write path would give, rather than by a second
/// opinion that can drift from this one.
[[nodiscard]] bool matches_kind(std::string_view kind, std::string_view value);

/// @brief The longest text a site name may carry, counted in Unicode code points rather than bytes.
inline constexpr std::size_t SITE_NAME_MAX_CODE_POINTS = 120;

/// @brief The longest text a site tagline may carry, counted in Unicode code points rather than bytes.
///
/// The tagline is rendered into every page's header under the brand, so it shares the site name's value rule
/// with a larger cap: valid UTF-8, no control character, at most this many code points.
inline constexpr std::size_t TAGLINE_MAX_CODE_POINTS = 160;

/// @brief The refusal for the first value rule @p key's @p value breaks, naming the key and the reason.
///
/// A value that reaches page text, a mail link or canonical metadata is checked here rather than only in the
/// template: text must be valid UTF-8, carry no control character (C0 U+0000-U+001F, U+007F and C1
/// U+0080-U+009F), and stay within the key's limit; `site.base_url` must also be a bare http(s) origin. The table knows no string grammar, so the write path,
/// the plan path and the apply path all call this one function and refuse the same values with the same
/// message.
///
/// @param key The catalogue key the value belongs to; only keys with a rule are constrained.
/// @param value The value as it arrived, before it is stored.
/// @return The sentence to refuse with; empty when the value breaks no rule for that key.
[[nodiscard]] std::string key_refusal(std::string_view key, std::string_view value);

/// @brief The refusal when @p locale_default is not one of the tags listed in @p locales.
///
/// Both values go through the same tag grammar as `key_refusal`: `locales` is a comma-separated list of
/// lowercase BCP-47-style tags with spaces or tabs allowed around each entry, and `locale_default` is one tag.
/// A malformed list or tag is refused with the same message `key_refusal` gives that key.
/// The write path and the plan path compute the effective pair (the incoming value, else the stored row,
/// else the declared default) and refuse the change with this message, so a default the site does not
/// declare can never be stored.
///
/// @param locales The comma-separated `site.locales` list.
/// @param locale_default The `site.locale_default` tag that must appear in @p locales.
/// @return The sentence to refuse with; empty when the default is one of the listed tags.
[[nodiscard]] std::string locale_pair_refusal(std::string_view locales, std::string_view locale_default);

/// @brief Applies catalogued changes to the settings table.
///
/// @param database The connection; the caller owns the transaction.
/// @param catalogue The keys this build understands.
/// @param changes The values to store.
/// @param actor The account the change is attributed to, produced by the surface.
/// @return Success, or the first change that was refused.
///
/// A key that is not in the catalogue is refused rather than created: the catalogue is the only place a key
/// comes into existence, and a table row cannot widen it. A value that does not match its declared kind is
/// refused before the write, so the table's own constraint is the backstop rather than the explanation.
///
/// A secret may be written here — that is how a credential is rotated — and the audit trigger stores
/// `<redacted>` for it. Nothing on this path may return the value it was given.
/// @brief Whether any change in @p changes targets a key the catalogue marks secret.
///
/// A secret is a credential, so writing one is a second authority rather than an ordinary settings edit.
/// The catalogue is the one place that answers the question, so neither surface has to guess by name.
/// @param catalogue The keys this build knows.
/// @param changes The changes a request asked to make.
[[nodiscard]] auto writes_a_secret(const std::vector<CatalogueEntry>& catalogue,
                                   const std::vector<SettingChange>& changes) -> bool;

[[nodiscard]] Result<void> apply_settings(db::connection& database,
                                          const std::vector<CatalogueEntry>& catalogue,
                                          const std::vector<SettingChange>& changes,
                                          const Actor& actor);

}  // namespace cms::api
