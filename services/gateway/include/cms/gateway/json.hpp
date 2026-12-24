#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway {

/// @brief Escapes a string as a JSON string literal including quotes.
[[nodiscard]] std::string json_quote(std::string_view text);

/// @brief Writes a complete JSON document with correct comma placement.
class JsonWriter {
 public:
  JsonWriter();

  /// @brief Opens an object value.
  JsonWriter& begin_object();

  /// @brief Closes the current object.
  JsonWriter& end_object();

  /// @brief Opens an array value.
  JsonWriter& begin_array();

  /// @brief Closes the current array.
  JsonWriter& end_array();

  /// @brief Writes an object key before its value.
  JsonWriter& key(std::string_view name);

  /// @brief Writes an escaped string value.
  JsonWriter& string(std::string_view value);

  /// @brief Writes an integer value.
  JsonWriter& number(std::int64_t value);

  /// @brief Writes a boolean value.
  JsonWriter& boolean(bool value);

  /// @brief Writes an explicit null value.
  JsonWriter& null_value();

  /// @brief Writes a pre-serialized JSON value.
  JsonWriter& raw(std::string_view json);

  /// @brief Returns the serialized document.
  [[nodiscard]] std::string str() const { return out_; }

 private:
  void separate_value();
  std::string out_;
  std::vector<bool> has_value_;
  bool after_key_{false};
};

/// @brief Extracts flat top-level string fields from a JSON object.
[[nodiscard]] bool parse_flat_json_strings(std::string_view json,
                                           std::vector<std::pair<std::string, std::string>>& fields);

}  // namespace cms::gateway
