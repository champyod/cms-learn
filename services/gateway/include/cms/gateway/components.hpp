#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/html.hpp>

namespace cms::gateway::ui {

using html::Html;
using html::TrustedHtml;

enum class AlertTone : std::uint8_t {
  info,
  warning,
  error,
};

/// @brief Shell options shared by every full page.
struct PageShellOptions {
  std::string title;
  std::string locale{"en"};
  std::string description;
  std::string display_name;
  std::string csrf_token;
  std::string active_nav;
  bool is_signed_in{false};
  bool is_admin{false};
  std::string query;
  std::vector<std::string> scripts;
};

/// @brief One text input field with label, help and error state.
struct InputModel {
  std::string id;
  std::string name;
  std::string label;
  std::string type{"text"};
  std::string value;
  std::string autocomplete;
  std::string inputmode;
  std::string pattern;
  int maxlength{0};
  std::string help;
  std::string error;
  bool is_required{false};
};

/// @brief One select field with options.
struct SelectModel {
  std::string id;
  std::string name;
  std::string label;
  std::vector<std::pair<std::string, std::string>> options;
  std::string selected;
  std::string help;
  std::string error;
};

/// @brief One textarea field.
struct TextareaModel {
  std::string id;
  std::string name;
  std::string label;
  std::string value;
  std::string help;
  std::string error;
  int rows{12};
  bool is_code{false};
  bool is_read_only{false};
};

/// @brief A generic data table with a caption.
struct TableModel {
  std::string caption;
  std::vector<std::string> headers;
  std::vector<std::vector<std::string>> rows;
  std::string empty_message;
};

/// @brief The task submission form model.
struct SubmissionFormModel {
  std::string task_slug;
  std::string csrf_token;
  std::string starter_source;
  std::string language;
  std::vector<std::string> languages;
  std::string error;
  std::string locale{"en"};
};

/// @brief Renders the rounded navigation header and skip link.
[[nodiscard]] Html page_shell(const PageShellOptions& options, const Html& body);

/// @brief Renders a navigation bar.
[[nodiscard]] Html top_nav(const PageShellOptions& options);

/// @brief Renders a status alert.
[[nodiscard]] Html alert(AlertTone tone, std::string_view message);

/// @brief Renders a button.
[[nodiscard]] Html button(std::string_view label, std::string_view type = "submit",
                          std::string_view variant = "primary");

/// @brief Renders a labelled text input.
[[nodiscard]] Html form_input(const InputModel& model);

/// @brief Renders a labelled select.
[[nodiscard]] Html select_field(const SelectModel& model);

/// @brief Renders a labelled textarea.
[[nodiscard]] Html textarea_field(const TextareaModel& model);

/// @brief Renders a data table.
[[nodiscard]] Html table(const TableModel& model);

/// @brief Renders an empty state block.
[[nodiscard]] Html empty_state(std::string_view title, std::string_view message);

/// @brief Renders a status badge.
[[nodiscard]] Html badge(std::string_view text, std::string_view tone = "neutral");

/// @brief Renders a card with a title and body.
[[nodiscard]] Html card(std::string_view title, const Html& body, std::string_view lang = "en");

/// @brief Renders a pre-sanitized statement fragment.
[[nodiscard]] Html statement_block(const TrustedHtml& statement,
                                   std::string_view lang = "en");

/// @brief Renders one Native MathML element without inline style.
[[nodiscard]] Html math_element(std::string_view display, const Html& children);

/// @brief Renders a MathML identifier.
[[nodiscard]] Html math_mi(std::string_view text);

/// @brief Renders a MathML number.
[[nodiscard]] Html math_mn(std::string_view text);

/// @brief Renders a MathML operator.
[[nodiscard]] Html math_mo(std::string_view text);

/// @brief Renders a MathML row.
[[nodiscard]] Html math_mrow(const std::vector<Html>& children);

/// @brief Renders a MathML fraction.
[[nodiscard]] Html math_mfrac(const Html& numerator, const Html& denominator);

/// @brief Renders a MathML square root.
[[nodiscard]] Html math_msqrt(const Html& radicand);

/// @brief Renders the CodeMirror mount point with its textarea fallback contract.
[[nodiscard]] Html editor_island(std::string_view field_id);

  /// @brief Renders the live verdict panel subscribed to an SSE stream.
  [[nodiscard]] Html verdict_panel(std::string_view stream_url,
                                   const std::vector<TestCaseResult>& tests = {},
                                   std::string_view locale = "en");

/// @brief Renders the submission form whose textarea works without the island.
[[nodiscard]] Html submission_form(const SubmissionFormModel& model);

/// @brief Renders a task card in the bank list.
[[nodiscard]] Html task_card(const TaskSummary& task, std::string_view locale = "en");

/// @brief Renders the classroom tab navigation.
[[nodiscard]] Html classroom_tabs(std::string_view classroom_id, std::string_view active,
                                  std::string_view locale = "en");

/// @brief Renders a paragraph of escaped text.
[[nodiscard]] Html paragraph(std::string_view text);

/// @brief Renders a link with escaped text.
[[nodiscard]] Html link(std::string_view href, std::string_view label);

/// @brief Renders a preformatted code block.
[[nodiscard]] Html preformatted(std::string_view text);

/// @brief Appends the content locale query to a same-origin path.
[[nodiscard]] std::string localized_href(std::string_view path, std::string_view locale);

  /// @brief Maps a judge verdict code to a reader-facing label.
  [[nodiscard]] std::string verdict_label(std::string_view verdict,
                                          std::string_view locale = "en");

/// @brief Maps a language code to a reader-facing label.
[[nodiscard]] std::string language_label(std::string_view language);

  /// @brief Maps a difficulty code to a reader-facing label.
  [[nodiscard]] std::string difficulty_label(std::string_view difficulty,
                                             std::string_view locale = "en");

/// @brief Normalizes a declared content language to the supported tags.
[[nodiscard]] std::string normalized_content_language(std::string_view declared);

}  // namespace cms::gateway::ui
