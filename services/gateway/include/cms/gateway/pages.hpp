#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/components.hpp>

namespace cms::gateway::pages {

/// @brief Renders the password sign-in page with passkey and OIDC entry points.
[[nodiscard]] ui::Html auth_sign_in(const SessionActor& actor, std::string_view locale,
                                    std::string_view error, std::string_view next,
                                    std::string_view email = "",
                                    std::string_view raw_query = "");

/// @brief Renders the passkey sign-in page.
[[nodiscard]] ui::Html auth_passkey(const SessionActor& actor, std::string_view locale,
                                    std::string_view error, std::string_view next = "",
                                    std::string_view raw_query = "");

/// @brief Renders the TOTP verification page.
[[nodiscard]] ui::Html auth_totp(const SessionActor& actor, std::string_view locale,
                                 std::string_view error, std::string_view next = "",
                                 std::string_view raw_query = "");

/// @brief Renders the school OIDC entry page.
[[nodiscard]] ui::Html auth_oidc(const SessionActor& actor, std::string_view locale,
                                 std::string_view error, std::string_view raw_query = "");

/// @brief Renders the admin step-up page.
[[nodiscard]] ui::Html auth_step_up(const SessionActor& actor, std::string_view locale,
                                    std::string_view error, std::string_view next,
                                    std::string_view raw_query = "");

/// @brief Renders the task bank page.
[[nodiscard]] ui::Html task_bank(const SessionActor& actor, std::string_view locale,
                                 const TaskPage& page, const TaskQuery& query,
                                 std::string_view raw_query = "");

/// @brief Renders the problem solver page with editor island and verdict stream.
[[nodiscard]] ui::Html problem_solver(const SessionActor& actor, std::string_view locale,
                                      const TaskDetail& task, std::string_view language,
                                      std::string_view error,
                                      std::string_view content_language,
                                      std::string_view raw_query = "");

/// @brief Renders a submission status page.
[[nodiscard]] ui::Html submission_status(const SessionActor& actor, std::string_view locale,
                                         const SubmissionStatus& status,
                                         std::string_view raw_query = "");

/// @brief Renders the classroom stream and announcements page.
[[nodiscard]] ui::Html classroom_stream(const SessionActor& actor, std::string_view locale,
                                        const ClassroomStream& stream, std::string_view error,
                                        std::string_view draft_title = "",
                                        std::string_view draft_body = "",
                                        std::string_view raw_query = "");

/// @brief Renders the classroom index page.
[[nodiscard]] ui::Html classroom_index(const SessionActor& actor, std::string_view locale,
                                       const std::vector<ClassroomSummary>& classrooms,
                                       std::string_view raw_query = "");

/// @brief Renders the classroom assignments page.
[[nodiscard]] ui::Html classroom_assignments(const SessionActor& actor, std::string_view locale,
                                             std::string_view classroom_id,
                                             std::string_view classroom_name,
                                             const std::vector<Assignment>& assignments,
                                             std::string_view content_language,
                                             std::string_view raw_query = "");

/// @brief Renders the classroom people page.
[[nodiscard]] ui::Html classroom_people(const SessionActor& actor, std::string_view locale,
                                        std::string_view classroom_id,
                                        std::string_view classroom_name,
                                        const std::vector<Person>& people,
                                        std::string_view content_language,
                                        std::string_view raw_query = "");

/// @brief Renders the classroom grades page.
[[nodiscard]] ui::Html classroom_grades(const SessionActor& actor, std::string_view locale,
                                        std::string_view classroom_id,
                                        std::string_view classroom_name,
                                        const std::vector<GradeRow>& grades,
                                        std::string_view content_language,
                                        std::string_view raw_query = "");

/// @brief Renders the classroom similarity page.
[[nodiscard]] ui::Html classroom_similarity(const SessionActor& actor, std::string_view locale,
                                            std::string_view classroom_id,
                                            std::string_view classroom_name,
                                            const std::vector<SimilarityPair>& pairs,
                                            std::string_view content_language,
                                            std::string_view raw_query = "");

/// @brief Renders the admin control panel overview.
[[nodiscard]] ui::Html admin_overview(const SessionActor& actor, std::string_view locale,
                                      const AdminOverview& overview,
                                      std::string_view raw_query = "");

/// @brief Renders the admin accounts page.
[[nodiscard]] ui::Html admin_accounts(const SessionActor& actor, std::string_view locale,
                                      const std::vector<AccountRow>& accounts,
                                      std::string_view raw_query = "");

/// @brief Renders the admin settings page.
[[nodiscard]] ui::Html admin_settings(const SessionActor& actor, std::string_view locale,
                                      const std::vector<SettingRow>& settings,
                                      std::string_view raw_query = "");

/// @brief Renders the admin audit page.
[[nodiscard]] ui::Html admin_audit(const SessionActor& actor, std::string_view locale,
                                   const std::vector<AuditRow>& audit,
                                   std::string_view raw_query = "");

/// @brief Renders an error page with the gateway shell.
[[nodiscard]] ui::Html error_page(int status, std::string_view locale, std::string_view title,
                                  std::string_view message,
                                  const SessionActor& actor = SessionActor{},
                                  std::string_view raw_query = "");

}  // namespace cms::gateway::pages
