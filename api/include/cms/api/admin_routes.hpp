#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <cms/api/actor.hpp>
#include <cms/api/classroom_comparison.hpp>
#include <cms/api/task_plan.hpp>
#include <cms/object_store.hpp>
#include <cms/api/admin_actions.hpp>
#include <cms/api/web.hpp>
#include <cms/db/connection.hpp>
#include <cms/error.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {

/// @brief One learner, as the panel's home page lists it.
struct LearnerRow {
  std::string id;
  std::string handle;
  std::string status;
  std::string level;
};

/// @brief The learners the panel lists, in handle order.
[[nodiscard]] Result<std::vector<LearnerRow>> read_learner_roster(db::connection& database);

/// @brief The handle the panel greets, read from the administrator the session names.
[[nodiscard]] Result<std::string> read_admin_handle(db::connection& database,
                                                    std::string_view admin_id);

/// @brief One role the grant form can offer.
struct RoleRow {
  std::string id;
  std::string name;
};

/// @brief One administrator the grant form can offer.
struct AdminRow {
  std::string id;
  std::string handle;
};

/// @brief The roles a grant can name, in name order.
[[nodiscard]] Result<std::vector<RoleRow>> read_roles(db::connection& database);

/// @brief The administrators a grant can name, in handle order.
[[nodiscard]] Result<std::vector<AdminRow>> read_administrators(db::connection& database);

/// @brief One school the panel lists and the signup form offers.
struct OrganisationRow {
  std::string id;
  std::string name;
};

/// @brief The schools an administrator added, in name order.
[[nodiscard]] Result<std::vector<OrganisationRow>> read_organisations(db::connection& database);

/// @brief The panel's schools page: the list an administrator adds to, and the signup form reads.
inline constexpr std::string_view ORGANISATIONS_PATH = "/admin/orgs";
inline constexpr std::string_view COMPARISONS_PATH = "/admin/comparisons";
inline constexpr std::string_view PUBLISH_PATH = "/admin/publish";
inline constexpr std::string_view APPROVE_TASK_PATH = "/admin/approve-task";
inline constexpr std::string_view CLOSE_ACCOUNT_PATH = "/admin/close-account";

struct ComparisonPage {
  std::string classroom;
  std::string task;
  std::string version;
  bool has_query{false};
  std::string error_message;
  std::vector<ComparisonRow> pairs;
};

struct PanelActionForm {
  std::string csrf_token;
  std::string notice;
  std::string message;
};

[[nodiscard]] nlohmann::json comparisons_model(const Locale& locale, std::string_view site_name,
                                               const ComparisonPage& page,
                                               std::string_view site_tagline = {},
                                               std::string_view site_base_url = {},
                                               std::string_view site_contact_email = {});

[[nodiscard]] nlohmann::json publish_model(const Locale& locale, std::string_view site_name,
                                           const PanelActionForm& form,
                                           std::string_view site_tagline = {},
                                           std::string_view site_base_url = {},
                                           std::string_view site_contact_email = {});

[[nodiscard]] nlohmann::json approve_task_model(const Locale& locale, std::string_view site_name,
                                                const PanelActionForm& form,
                                                std::string_view site_tagline = {},
                                                std::string_view site_base_url = {},
                                                std::string_view site_contact_email = {});

[[nodiscard]] nlohmann::json close_account_model(const Locale& locale, std::string_view site_name,
                                                 const PanelActionForm& form,
                                                 std::string_view site_tagline = {},
                                                 std::string_view site_base_url = {},
                                                 std::string_view site_contact_email = {});

/// @brief Builds the model `admin_orgs.html` renders from.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the header.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
[[nodiscard]] nlohmann::json organisations_model(const Locale& locale, std::string_view site_name,
                                                 const std::vector<OrganisationRow>& organisations,
                                                 std::string_view csrf_token,
                                                 std::string_view site_tagline = {},
                                                 std::string_view site_base_url = {},
                                                 std::string_view site_contact_email = {});

struct PanelHome {
  std::string admin_handle;
  std::string csrf_token;
  std::string notice;
  std::string message;
  std::vector<LearnerRow> learners;
  std::vector<RoleRow> roles;
  std::vector<AdminRow> administrators;
};

/// @brief Builds the model `admin_home.html` renders from.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the header.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
[[nodiscard]] nlohmann::json panel_model(const Locale& locale, std::string_view site_name,
                                         const PanelHome& home,
                                         std::string_view site_tagline = {},
                                         std::string_view site_base_url = {},
                                         std::string_view site_contact_email = {});

/// @brief The actions the panel's forms can post.
enum class PanelAction : std::uint8_t {
  create_learner,
  create_admin,
  approve,
  revoke_admin,
  close_account,
  issue_verification,
  grant_role,
  save_task_draft,
  create_generation_job,
  publish_task,
  approve_task,
  create_organisation,
};

/// @brief Runs @p action as @p actor, reading only that action's own fields from @p body.
///
/// The body cannot name the actor: @p actor is the account the session resolved to, and the fields read
/// here are the ones the form shows.
[[nodiscard]] Result<ActionOutcome> perform_panel_action(db::connection& database,
                                                         const SettingsSnapshot& settings,
                                                         const Actor& actor, PanelAction action,
                                                         std::string_view body);

/// @brief What the authoring form shows: the types, and the fields of the one that was chosen.
struct TaskForm {
  std::string csrf_token;
  std::string notice;
  std::string message;
  std::vector<TaskTypeRow> types;
  std::string selected_type;
};

/// @brief Builds the model `admin_task_form.html` renders from. Every key the template reads is set here.
/// @param site_tagline The installation's own tagline; empty renders no tagline in the header.
/// @param site_base_url The site's public origin; empty renders no canonical link.
/// @param site_contact_email The address the footer shows; empty renders no contact link.
[[nodiscard]] nlohmann::json task_form_model(const Locale& locale, std::string_view site_name,
                                             const TaskForm& form,
                                             std::string_view site_tagline = {},
                                             std::string_view site_base_url = {},
                                             std::string_view site_contact_email = {});

/// @brief Registers the administrator panel: the home page and the actions it posts.
///
/// @param database_config The pool sessions, authority and the roster are read through.
/// @param store The settings the account actions read their policy from.
/// @param template_root The directory the page is rendered from.
/// @param panel_port The listener port the panel was mounted on; a request arriving on any other port is
/// refused, which is what keeps the panel off the public listener.
///
/// The acting account is the one the session names, never a field of the request. A request without a
/// live administrator session is redirected to `/signin`, and one whose session is not an administrator
/// is refused. Every POST compares the session's token before any action runs.
/// @param store_config The object store the task bytes live in; empty means no store is configured, and a
/// request that needs one is refused rather than served from nothing.
auto register_admin_routes(const std::shared_ptr<const db::connection_config>& database_config,
                           const std::shared_ptr<SettingsStore>& store,
                           std::string_view template_root, std::uint16_t panel_port,
                           const store::StoreConfig& store_config = {}) -> void;

}  // namespace cms::api
