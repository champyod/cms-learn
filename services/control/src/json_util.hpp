#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <cms/error.hpp>

namespace cms::control::detail {

struct JsonValue;

using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

/// @brief Minimal strict JSON value backed by sorted-key maps for canonical serialization.
struct JsonValue {
  using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject>;

  Storage value{nullptr};

  [[nodiscard]] auto is_null() const noexcept -> bool { return std::holds_alternative<std::nullptr_t>(value); }
  [[nodiscard]] auto is_bool() const noexcept -> bool { return std::holds_alternative<bool>(value); }
  [[nodiscard]] auto is_int() const noexcept -> bool { return std::holds_alternative<std::int64_t>(value); }
  [[nodiscard]] auto is_double() const noexcept -> bool { return std::holds_alternative<double>(value); }
  [[nodiscard]] auto is_string() const noexcept -> bool { return std::holds_alternative<std::string>(value); }
  [[nodiscard]] auto is_array() const noexcept -> bool { return std::holds_alternative<JsonArray>(value); }
  [[nodiscard]] auto is_object() const noexcept -> bool { return std::holds_alternative<JsonObject>(value); }

  [[nodiscard]] auto as_bool() const -> bool { return std::get<bool>(value); }
  [[nodiscard]] auto as_int() const -> std::int64_t { return std::get<std::int64_t>(value); }
  [[nodiscard]] auto as_string() const -> const std::string& { return std::get<std::string>(value); }
  [[nodiscard]] auto as_array() const -> const JsonArray& { return std::get<JsonArray>(value); }
  [[nodiscard]] auto as_object() const -> const JsonObject& { return std::get<JsonObject>(value); }
  [[nodiscard]] auto as_object_mut() -> JsonObject& { return std::get<JsonObject>(value); }
};

/// @brief Parses JSON strictly rejecting duplicate keys, control characters, deep nesting, and trailing data.
[[nodiscard]] auto parse_json_strict(std::string_view input) -> Result<JsonValue>;

/// @brief Serializes a JsonValue canonically with lexicographically sorted keys and minimal whitespace.
[[nodiscard]] auto to_canonical_json(const JsonValue& value) -> std::string;

/// @brief Appends a properly escaped JSON string literal including surrounding quotes.
void append_json_string(std::string& out, std::string_view text);

/// @brief Encodes raw bytes as lowercase hexadecimal.
[[nodiscard]] auto bytes_to_hex(const std::uint8_t* data, std::size_t size) -> std::string;

/// @brief Generates a random lowercase hex UUID-like v4 identifier using libsodium.
[[nodiscard]] auto generate_request_id() -> std::string;

/// @brief Trims leading and trailing ASCII whitespace.
[[nodiscard]] auto trim_ascii(std::string_view text) noexcept -> std::string_view;

}  // namespace cms::control::detail
