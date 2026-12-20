#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::generate {

/// @brief What step 1 receives: the authoring rows the teacher sets, with a blank row marked "not set".
///
/// A blank row is not a missing value and not a default this code invented: the prompt says the row is unset,
/// which is what is true. It once said "(the template's)", naming a source that exists nowhere in this
/// repository, so a reader of the prompt was told a template supplied the row while nothing ever did.
/// `topics` and `difficulty` are the two the form requires, and they are the two a run is refused without. There
/// is no separate technique row: the task's technique is its first topic, because the content gate requires a
/// technique to be one of the task's topics, so
/// a second field holding the same id would be one value written twice.
struct Brief {
  std::string difficulty;
  std::vector<std::string> topics;
  std::string io;
  std::string constraints;
  std::string answer_contract;
  std::string subtasks;
  std::string limits;
  std::string misdirection;
  std::string title;
  std::string description;
  std::vector<std::string> locales;
  std::string brief;
  std::string cast;
  /// @brief How the task counts marks, as its own field states it. A task scoring per case carries no groups.
  std::string score_mode;
};

/// @brief Checks the two rows the authoring form requires.
/// @return Nothing when both are set, or one refusal naming every row that is blank.
[[nodiscard]] auto refuse_incomplete_brief(const Brief& brief) -> Result<void>;

/// @brief Renders the brief as the fact block a prompt carries, one labelled row per line, blanks kept.
[[nodiscard]] auto render_brief(const Brief& brief) -> std::string;

}  // namespace cms::generate
