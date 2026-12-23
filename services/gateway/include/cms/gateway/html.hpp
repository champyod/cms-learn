#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway::html {

/// @brief The only pre-sanitized fragments the gateway accepts raw.
enum class SanitizedSource : std::uint8_t {
  statement_html,
  announcement_html,
  mathml,
};

/// @brief Markup that was sanitized by its owning service before crossing into the gateway.
///
/// Only the three sanitized sources can produce one, and the validator refuses active content
/// so a caller cannot smuggle raw script, event handlers or inline style through it.
class TrustedHtml {
 public:
  TrustedHtml() = default;

  /// @brief Validates a pre-sanitized fragment and wraps it for raw rendering.
  [[nodiscard]] static std::optional<TrustedHtml> from_sanitized(SanitizedSource source,
                                                                 std::string_view fragment);

  /// @brief Returns the already-safe markup.
  [[nodiscard]] std::string_view fragment() const noexcept { return value_; }

 private:
  explicit TrustedHtml(std::string value) : value_(std::move(value)) {}
  std::string value_;
};

/// @brief An HTML attribute value; nullopt renders a boolean attribute.
struct Attribute {
  std::string name;
  std::optional<std::string> value;
};

/// @brief An escaped HTML fragment.
///
/// Constructing from text escapes it, so a value crossed into markup without escaping is a
/// compile-time type error rather than a runtime omission.
class Html {
 public:
  Html() = default;
  Html(std::string_view text);
  Html(const TrustedHtml& trusted);
  Html(const Html&) = default;
  Html(Html&&) noexcept = default;
  Html& operator=(const Html&) = default;
  Html& operator=(Html&&) noexcept = default;

  /// @brief Appends another already-safe fragment.
  Html& operator+=(const Html& other);

  /// @brief Escapes and appends plain text.
  void append(std::string_view text);

  /// @brief The serialized markup.
  [[nodiscard]] std::string_view str() const noexcept { return value_; }

  /// @brief Whether the fragment is empty.
  [[nodiscard]] bool empty() const noexcept { return value_.empty(); }

  /// @brief The serialized byte length.
  [[nodiscard]] std::size_t size() const noexcept { return value_.size(); }

 private:
  struct RawTag {};
  Html(std::string value, RawTag) : value_(std::move(value)) {}
  std::string value_;

  friend Html document_type();
  friend Html element(std::string_view tag, const std::vector<Attribute>& attributes,
                      const std::vector<Html>& children);
  friend Html void_element(std::string_view tag, const std::vector<Attribute>& attributes);
  friend Html script_ref(std::string_view source);
};

/// @brief Escapes text for text and attribute contexts.
[[nodiscard]] std::string escape_html(std::string_view text);

/// @brief Builds an attribute with an escaped value.
[[nodiscard]] Attribute attr(std::string name, std::string value);

/// @brief Builds a boolean attribute such as hidden or defer.
[[nodiscard]] Attribute boolean_attr(std::string name);

/// @brief Renders a validated element with escaped attributes and safe children.
[[nodiscard]] Html element(std::string_view tag, const std::vector<Attribute>& attributes,
                           const std::vector<Html>& children);

/// @brief Renders a validated void element.
[[nodiscard]] Html void_element(std::string_view tag, const std::vector<Attribute>& attributes);

/// @brief Renders a deferred same-origin script tag.
[[nodiscard]] Html script_ref(std::string_view source);

/// @brief Renders the HTML5 doctype.
[[nodiscard]] Html document_type();

/// @brief Concatenates fragments without losing escaping.
template <class... Parts>
[[nodiscard]] Html concat(Parts&&... parts) {
  Html out;
  static_cast<void>(std::initializer_list<int>{
      (out += Html(std::forward<Parts>(parts)), 0)...});
  return out;
}

}  // namespace cms::gateway::html
