#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Minimal strict JSON value used for WebAuthn, OIDC, and JWKS payloads.
struct JsonValue {
  enum class Type : std::uint8_t { null_value, boolean, integer, number, string, array, object };

  Type type{Type::null_value};
  bool boolean_value{false};
  std::int64_t integer_value{0};
  double number_value{0.0};
  std::string string_value;
  std::vector<JsonValue> array_value;
  std::map<std::string, JsonValue, std::less<>> object_value;

  /// @brief Whether this value is a JSON object.
  [[nodiscard]] auto is_object() const noexcept -> bool { return type == Type::object; }
  /// @brief Whether this value is a JSON array.
  [[nodiscard]] auto is_array() const noexcept -> bool { return type == Type::array; }
  /// @brief Whether this value is a JSON string.
  [[nodiscard]] auto is_string() const noexcept -> bool { return type == Type::string; }

  /// @brief Looks up an object member by key; returns nullptr when absent or not an object.
  [[nodiscard]] auto find(std::string_view key) const noexcept -> const JsonValue*;
  /// @brief Reads a required string member.
  [[nodiscard]] auto string_at(std::string_view key) const -> Result<std::string>;
  /// @brief Reads a required integer member.
  [[nodiscard]] auto int_at(std::string_view key) const -> Result<std::int64_t>;
  /// @brief Reads a required boolean member.
  [[nodiscard]] auto bool_at(std::string_view key) const -> Result<bool>;
};

/// @brief Parses a strict JSON document (no trailing garbage, no duplicate keys, bounded depth).
[[nodiscard]] auto parse_json(std::string_view text) -> Result<JsonValue>;

/// @brief Escapes a string for embedding inside JSON double quotes (without the quotes).
[[nodiscard]] auto json_escape(std::string_view text) -> std::string;

}  // namespace cms::auth
