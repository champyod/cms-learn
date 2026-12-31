#pragma once

#include <string_view>

namespace cms::gateway::ui {

/// @brief Compiled EN/TH UI chrome message catalog.
struct Strings {
  std::string_view skip_to_content;
  std::string_view primary_nav;
  std::string_view nav_tasks;
  std::string_view nav_classrooms;
  std::string_view nav_admin;
  std::string_view sign_in;
  std::string_view sign_out;
  std::string_view footer_brand;
  std::string_view task_bank;
  std::string_view search_tasks;
  std::string_view search;
  std::string_view no_tasks_title;
  std::string_view no_tasks_empty;
  std::string_view next_page;
  std::string_view difficulty_prefix;
  std::string_view rating_prefix;
  std::string_view solved;
  std::string_view tag_prefix;
  std::string_view time_limit;
  std::string_view memory_limit;
  std::string_view difficulty;
  std::string_view examples;
  std::string_view example;
  std::string_view input;
  std::string_view output;
  std::string_view statement_unavailable;
  std::string_view language;
  std::string_view source_code;
  std::string_view source_help;
  std::string_view submit;
  std::string_view verdict;
  std::string_view waiting_judge;
  std::string_view submit_to_see;
  std::string_view verdict_tests;
  std::string_view column_test;
  std::string_view column_verdict;
  std::string_view column_time;
  std::string_view column_memory;
  std::string_view test_prefix;
  std::string_view submission;
  std::string_view status_prefix;
  std::string_view verdict_prefix;
  std::string_view not_scored;
  std::string_view back_to_bank;
  std::string_view classrooms;
  std::string_view classroom_sections;
  std::string_view tab_stream;
  std::string_view tab_assignments;
  std::string_view tab_people;
  std::string_view tab_grades;
  std::string_view tab_similarity;
  std::string_view open_task;
  std::string_view admin_control_panel;
  std::string_view overview;
  std::string_view accounts;
  std::string_view settings;
  std::string_view audit;
  std::string_view sign_in_title;
  std::string_view passkey_title;
  std::string_view two_factor_title;
  std::string_view school_sso_title;
  std::string_view admin_step_up_title;
  std::string_view error_prefix;
  std::string_view return_sign_in;
  std::string_view return_task_bank;
  std::string_view state_queued;
  std::string_view state_running;
  std::string_view state_finished;
  std::string_view state_failed;
  std::string_view state_pending;
  std::string_view verdict_ok;
  std::string_view verdict_wrong_answer;
  std::string_view verdict_wrong_format;
  std::string_view verdict_partially_correct;
  std::string_view verdict_failed;
  std::string_view verdict_check_failed;
  std::string_view verdict_time_limit;
  std::string_view verdict_memory_limit;
  std::string_view verdict_runtime_error;
  std::string_view verdict_compilation_error;
  std::string_view verdict_output_limit;
  std::string_view verdict_security_violation;
  std::string_view verdict_system_failed;
  std::string_view verdict_pending;
  std::string_view verdict_unknown;
  std::string_view difficulty_easy;
  std::string_view difficulty_medium;
  std::string_view difficulty_hard;
  std::string_view difficulty_unrated;
};

/// @brief Returns the compiled chrome catalog for @p locale (en or th; other tags fall back to en).
[[nodiscard]] const Strings& strings(std::string_view locale) noexcept;

/// @brief Normalizes any locale tag to the catalog's supported "en" or "th".
[[nodiscard]] std::string_view catalog_locale(std::string_view locale) noexcept;

}  // namespace cms::gateway::ui
