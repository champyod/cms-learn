#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::bank {

inline constexpr std::size_t MAX_HTML_NESTING_DEPTH = 32;
inline constexpr std::size_t MAX_STATEMENT_BYTES = 1U << 20U;
inline constexpr std::size_t MAX_LATEX_BYTES = 4096;

/// @brief Reports whether @p text is well-formed UTF-8 (no overlongs, surrogates or code points above U+10FFFF).
/// @param text Candidate byte string.
/// @return True when every byte belongs to a valid scalar value.
[[nodiscard]] auto is_valid_utf8(std::string_view text) noexcept -> bool;

/// @brief Converts one LaTeX math fragment into Native MathML Core with no inline styles.
/// @param latex Fragment without the surrounding dollar signs.
/// @param is_display True for `display="block"`, false for `display="inline"`.
/// @return A single `<math>` element, or `invalid_argument` naming the unsupported construct.
[[nodiscard]] auto latex_to_mathml(std::string_view latex, bool is_display) -> Result<std::string>;

/// @brief Reduces untrusted HTML to the closed prose + MathML Core allowlist.
///
/// Disallowed elements are unwrapped, script-like elements are removed with their content, every
/// `style` / `on*` attribute and every non-http(s)/mailto/fragment URL is dropped, links gain
/// `rel="noopener noreferrer"`, and the result is idempotent under a second pass.
/// @param html Untrusted fragment.
/// @return Canonical sanitized fragment, or `invalid_argument` for invalid UTF-8, oversize input or
///         nesting deeper than MAX_HTML_NESTING_DEPTH.
[[nodiscard]] auto sanitize_html(std::string_view html) -> Result<std::string>;

/// @brief Publish-time pipeline: Markdown (with raw HTML and `$...$` / `$$...$$` math) to sanitized HTML.
/// @param markdown Untrusted statement source.
/// @return Sanitized fragment whose math is Native MathML; never contains `style=`, `<script>` or `on*=`.
[[nodiscard]] auto render_statement_html(std::string_view markdown) -> Result<std::string>;

}  // namespace cms::bank
