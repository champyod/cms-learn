#pragma once

#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/settings_defaults.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms {

/// The one read-a-setting-and-fall-back rule.
///
/// A stored row is what an operator changed; when there is no row the declared default is the site's answer
/// (`cms/settings_defaults.hpp`). Three services used to implement that rule separately — the api with three
/// functions and its own default lookup, the judge behind its own query, the core template with no default at
/// all — and a rule written three times is a rule that can be three different answers. Every reader below
/// answers from a snapshot, so the only thing a service needs is the snapshot.

/// @brief The raw text: the stored value when it holds one, otherwise the declared default.
/// @return An empty view when neither exists, which the caller can tell from a declared empty default only by
/// checking the catalogue.
[[nodiscard]] inline auto setting_text_of(const SettingsSnapshot& snapshot, std::string_view key) noexcept
    -> std::string_view {
  if (const SettingValue* value = snapshot.find(key); value != nullptr) {
    if (const auto* text = std::get_if<std::string>(value); text != nullptr) {
      return *text;
    }
  }
  return setting_default_of(key);
}

/// @brief The setting as a flag, defaulting to the declared default when the row is absent or holds another kind.
[[nodiscard]] inline auto setting_flag(const SettingsSnapshot& snapshot, std::string_view key) noexcept -> bool {
  if (const SettingValue* value = snapshot.find(key); value != nullptr) {
    if (const auto* flag = std::get_if<bool>(value); flag != nullptr) {
      return *flag;
    }
  }
  return setting_default_of(key) == "true";
}

/// @brief The setting as text, copying the value so a caller can hold it past the snapshot's lifetime.
[[nodiscard]] inline auto setting_text(const SettingsSnapshot& snapshot, std::string_view key) -> std::string {
  return std::string{setting_text_of(snapshot, key)};
}

/// @brief The setting as a whole number.
///
/// A row stores its typed value; the declared default is text, so it is parsed here once rather than by every
/// caller. A default that is not a number answers zero, which is the same answer the catalogue would give a
/// key it declares as an empty int.
[[nodiscard]] inline auto setting_number(const SettingsSnapshot& snapshot, std::string_view key) noexcept
    -> std::int64_t {
  if (const SettingValue* value = snapshot.find(key); value != nullptr) {
    if (const auto* number = std::get_if<std::int64_t>(value); number != nullptr) {
      return *number;
    }
  }
  const auto text = setting_default_of(key);
  auto parsed = std::int64_t{};
  const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
  return error == std::errc{} && stop == text.data() + text.size() ? parsed : std::int64_t{0};
}

/// @brief The stored value in text form, whatever kind it holds, or the declared default when no row exists.
///
/// The judge hands a compiler dialect and a verdict level to another process as text, and those rows are typed;
/// a text-only reader would answer the declared default for a stored number, which is wrong twice — the
/// operator's value is ignored, and a default is used for a key that has a row.
[[nodiscard]] inline auto setting_value_text(const SettingsSnapshot& snapshot,
                                             std::string_view key) -> std::string {
  if (const SettingValue* value = snapshot.find(key); value != nullptr) {
    if (const auto* text = std::get_if<std::string>(value); text != nullptr) {
      return *text;
    }
    if (const auto* flag = std::get_if<bool>(value); flag != nullptr) {
      return *flag ? "true" : "false";
    }
    if (const auto* number = std::get_if<std::int64_t>(value); number != nullptr) {
      return std::to_string(*number);
    }
  }
  return std::string{setting_default_of(key)};
}

}  // namespace cms
