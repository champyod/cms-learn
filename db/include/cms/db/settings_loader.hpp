#pragma once

#include <charconv>
#include <cstdint>
#include <exception>
#include <flat_map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

#include <cms/db/connection.hpp>
#include <cms/db/settings_query.hpp>
#include <cms/error.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::db {

/// @brief Every settings row as one immutable snapshot, each value parsed into the kind its row declares.
///
/// One loader for every service that reads settings: the api publishes it through a store, and the judge reads it
/// before a run. Two loaders would let the two services disagree about what an unset key means, which is the defect
/// the read-and-fall-back rule in `cms/settings_read.hpp` exists to prevent.
///
/// It is inline rather than a compiled object because the judge's worker library deliberately carries no transport:
/// only the executable links Drogon, and a loader in a separate object would force that dependency one layer up.
///
/// A row whose text does not match its declared kind is a failure rather than a silently dropped setting, and settings
/// rows with no version row are refused: the version is what tells a listener that a snapshot is newer.
namespace detail {

inline auto parse_bool(std::string_view text, SettingValue& out) -> bool {
  if (text == "true") {
    out = true;
    return true;
  }
  if (text == "false") {
    out = false;
    return true;
  }
  return false;
}

inline auto parse_int(std::string_view text, SettingValue& out) -> bool {
  auto value = std::int64_t{};
  const auto* first = text.data();
  const auto* last = first + text.size();
  const auto [stop, error] = std::from_chars(first, last, value);
  if (error != std::errc{} || stop != last) {
    return false;
  }
  out = value;
  return true;
}

/// The `kind` column says what the text is; a row whose text does not match its kind is a schema a reader cannot
/// trust, so it is a failure rather than a silently dropped setting.
inline auto parse_value(std::string_view kind, std::string_view text, SettingValue& out) -> bool {
  if (kind == "bool") {
    return parse_bool(text, out);
  }
  if (kind == "int") {
    return parse_int(text, out);
  }
  if (kind == "text") {
    out = std::string{text};
    return true;
  }
  return false;
}

}  // namespace detail

[[nodiscard]] inline auto load_settings(connection& database)
    -> Result<std::shared_ptr<const SettingsSnapshot>> {
  auto values = std::flat_map<std::string, SettingValue, std::less<>>{};
  for (const auto& row : database(settings_snapshot_query())) {
    const auto key = std::string{row.key};
    const auto kind = std::string_view{row.kind};
    const auto text = std::string_view{row.valueText};

    auto value = SettingValue{};
    if (!detail::parse_value(kind, text, value)) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          "setting " + key + " does not hold a value of its declared kind " + std::string{kind}));
    }
    values.emplace(key, std::move(value));
  }

  auto version = std::optional<std::int64_t>{};
  for (const auto& row : database(settings_version_query())) {
    version = std::int64_t{row.version};
  }
  // The trigger creates the counter row on the first settings write, so an empty database has none.
  // Rows without a counter are a different thing: something wrote settings without moving the version.
  if (!version.has_value() && !values.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "settings_meta holds no row although settings does, so the version cannot be trusted"));
  }

  return std::make_shared<const SettingsSnapshot>(SettingsSnapshot{version.value_or(0), std::move(values)});
}

}  // namespace cms::db
