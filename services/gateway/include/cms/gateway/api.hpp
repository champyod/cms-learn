#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/sse.hpp>

namespace cms::gateway::api {

/// @brief Serializes a task list page as a JSON object.
[[nodiscard]] std::string task_page_json(const TaskPage& page);

/// @brief Serializes a task detail as a JSON object.
[[nodiscard]] std::string task_detail_json(const TaskDetail& task, std::string_view sanitized_html);

/// @brief Serializes an accepted submission response.
[[nodiscard]] std::string submission_accepted_json(const SubmissionAccepted& accepted);

/// @brief Serializes submission status with per-test results.
[[nodiscard]] std::string submission_status_json(const SubmissionStatus& status);

/// @brief Serializes classroom assignments.
[[nodiscard]] std::string assignments_json(const std::vector<Assignment>& assignments);

/// @brief Serializes classroom people.
[[nodiscard]] std::string people_json(const std::vector<Person>& people);

/// @brief Serializes classroom grades.
[[nodiscard]] std::string grades_json(const std::vector<GradeRow>& grades);

/// @brief Serializes classroom similarity pairs.
[[nodiscard]] std::string similarity_json(const std::vector<SimilarityPair>& pairs);

/// @brief Serializes the admin overview.
[[nodiscard]] std::string admin_overview_json(const AdminOverview& overview);

/// @brief Serializes one API error envelope.
[[nodiscard]] std::string error_json(std::string_view code, std::string_view message);

/// @brief Serializes one per-test judge event for SSE delivery.
[[nodiscard]] std::string judge_test_event_json(const TestCaseResult& result,
                                                std::string_view run_state);

}  // namespace cms::gateway::api
