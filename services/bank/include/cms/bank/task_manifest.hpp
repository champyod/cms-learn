#pragma once

#include <cstdint>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::bank {

/// @brief Example case embedded in an imported task manifest.
struct ManifestExample {
  std::string input;
  std::string output;
};

/// @brief Subtask entry persisted in `task_revisions.subtasks_json`.
struct ManifestSubtask {
  std::int32_t position{0};
  std::int32_t points{0};
  std::vector<std::int32_t> depends_on_positions;
  std::int32_t test_count{0};
};

/// @brief Validated fields parsed from an `ImportGitTaskRequest.manifest_json` document.
struct TaskManifest {
  std::string task_id;
  std::string title_en;
  std::string title_th;
  std::int32_t difficulty{0};
  std::vector<std::string> topic_ids;
  std::int32_t time_limit_ms{0};
  std::int32_t memory_used_limit_mb{0};
  std::int32_t memory_reserved_limit_mb{0};
  std::int32_t points{100};
  std::string origin{"imported"};
  std::string task_kind{"batch"};
  std::string checker_kind{"token"};
  std::vector<std::string> allowed_languages;
  std::string subtasks_json{"[]"};
  std::string statement_en_markdown;
  std::string statement_th_markdown;
  std::vector<ManifestExample> examples;
  std::string starter_source;
};

/// @brief Parses a task manifest JSON document, failing loudly on every missing or malformed key.
/// @param manifest_json Raw UTF-8 JSON text.
/// @return Parsed manifest or `invalid_argument` naming the rejected keys.
[[nodiscard]] auto parse_task_manifest(std::string_view manifest_json) -> Result<TaskManifest>;

/// @brief Serialises examples to the persisted `examples_json` jsonb text.
/// @param examples Example cases in display order.
/// @return JSON array text.
[[nodiscard]] auto encode_examples_json(const std::vector<ManifestExample>& examples)
    -> std::string;

/// @brief Parses persisted `examples_json` back into example cases.
/// @param examples_json JSON array text.
/// @return Parsed examples, or `internal` when stored JSON is malformed.
[[nodiscard]] auto parse_examples_json(std::string_view examples_json)
    -> Result<std::vector<ManifestExample>>;

/// @brief Serialises subtask specs to the persisted `subtasks_json` text.
/// @param subtasks Subtask specs in position order.
/// @return JSON array text.
[[nodiscard]] auto encode_subtasks_json(std::span<const ManifestSubtask> subtasks)
    -> std::string;

/// @brief Parses persisted `subtasks_json` into subtask specs.
/// @param subtasks_json JSON array text.
/// @return Parsed subtasks, or `internal` when stored JSON is malformed.
[[nodiscard]] auto parse_subtasks_json(std::string_view subtasks_json)
    -> Result<std::vector<ManifestSubtask>>;

/// @brief Maps a numeric task difficulty to the display band used by the gateway.
/// @param difficulty Difficulty in 800..3500.
/// @return `easy`, `medium`, or `hard`.
[[nodiscard]] auto task_difficulty_label(std::int32_t difficulty) -> std::string_view;

/// @brief Canonical exact language token and its friendly display label.
struct LanguageSpec {
  std::string_view token;
  std::string_view label;
};

/// @brief The closed set of task language tokens, shared by bank and gateway enum mapping.
inline constexpr std::array<LanguageSpec, 10> LANGUAGE_SPECS{{
    {.token = "c17", .label = "C17"},
    {.token = "cpp11", .label = "C++11"},
    {.token = "cpp14", .label = "C++14"},
    {.token = "cpp17", .label = "C++17"},
    {.token = "cpp20", .label = "C++20"},
    {.token = "cpp23", .label = "C++23"},
    {.token = "python3_cpython", .label = "Python 3"},
    {.token = "python3_pypy", .label = "PyPy 3"},
    {.token = "java_lts", .label = "Java"},
    {.token = "rust", .label = "Rust"},
}};

/// @brief Maps one stored language identifier or legacy alias to its canonical exact token.
/// @param stored Stored identifier, e.g. `cpp20`, `c`, `cpp`, `python3_cpython`.
/// @return Canonical token from `LANGUAGE_SPECS`, or empty when the identifier is unknown.
[[nodiscard]] auto canonical_language_token(std::string_view stored) -> std::string_view;

/// @brief Maps stored language identifiers to exact solver-selector tokens.
/// @param allowed_languages Stored language identifiers.
/// @return Deduplicated exact tokens preserving variants such as `c17`, `cpp20`, `python3_cpython`.
[[nodiscard]] auto language_tokens(std::span<const std::string> allowed_languages)
    -> std::vector<std::string>;

}  // namespace cms::bank
