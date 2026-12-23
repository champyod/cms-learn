#include <cms/api/admin_routes.hpp>

#include <cms/api/generation_page.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <drogon/drogon.h>

#include <cms/api/actor.hpp>
#include <cms/api/authorize.hpp>
#include <cms/api/classroom_comparison.hpp>
#include <cms/api/csrf.hpp>
#include <cms/api/form_body.hpp>
#include <cms/api/http.hpp>
#include <cms/api/route_text.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/settings_route.hpp>
#include <cms/api/web.hpp>
#include <sqlpp23/sqlpp23.h>

#include <cms/capability.hpp>
#include <cms/db/connection.hpp>
#include <cms/db/field_advice.hpp>
#include <cms/db/tables.hpp>
#include <cms/db/transaction.hpp>
#include <cms/seal.hpp>
#include <cms/settings_snapshot.hpp>

namespace cms::api {
namespace {

constexpr std::string_view SESSION_COOKIE = "cms_session";
constexpr std::string_view SIGN_IN_PATH = "/signin";
constexpr std::string_view HOME_PATH = "/admin";
constexpr std::string_view ADMIN_KIND = "admin";
constexpr std::string_view CSRF_FIELD = "csrf_token";
constexpr std::string_view DONE_PARAMETER = "done";
constexpr std::string_view NO_PAGE_BODY = "no such page\n";
constexpr std::string_view ADMIN_ONLY_BODY = "the panel needs an administrator session\n";
constexpr std::string_view CSRF_REFUSED_BODY =
    "the form token is missing or does not belong to this session\n";

using Callback = std::function<void(const drogon::HttpResponsePtr&)>;

/// What every handler reads, built once when the routes are registered.
struct Panel {
  std::shared_ptr<const db::connection_config> database_config;
  std::shared_ptr<SettingsStore> store;
  std::shared_ptr<CsrfTokens> tokens;
  std::string template_root;
  std::uint16_t panel_port{0};
  /// The one client the task bytes are read through (ADR 0023). Empty when the deployment configured no
  /// store, which is a refusal on the route that needs it rather than an empty file.
  cms::store::StoreConfig store_config;
};

auto status_of(ErrorCode code) -> drogon::HttpStatusCode {
  switch (code) {
    case ErrorCode::invalid_argument:
      return drogon::k400BadRequest;
    case ErrorCode::not_found:
      return drogon::k404NotFound;
    case ErrorCode::permission_denied:
      return drogon::k403Forbidden;
    case ErrorCode::conflict:
      return drogon::k409Conflict;
    case ErrorCode::unavailable:
    case ErrorCode::internal:
      return drogon::k500InternalServerError;
  }
  return drogon::k500InternalServerError;
}

auto done_code(PanelAction action) -> std::string_view {
  switch (action) {
    case PanelAction::create_learner:
      return "learner-created";
    case PanelAction::create_admin:
      return "admin-created";
    case PanelAction::approve:
      return "learner-approved";
    case PanelAction::revoke_admin:
      return "admin-revoked";
    case PanelAction::close_account:
      return "account-closed";
    case PanelAction::issue_verification:
      return "verification-issued";
    case PanelAction::save_task_draft:
      return "draft-saved";
    case PanelAction::grant_role:
      return "role-granted";
    case PanelAction::create_generation_job:
      return "job-queued";
    case PanelAction::publish_task:
      return "task-published";
    case PanelAction::approve_task:
      return "task-approved";
    case PanelAction::create_organisation:
      return "organisation-created";
  }
  return {};
}

/// The panel answers only the listener it was mounted on. Drogon keeps one route table for every
/// listener, so the port the request arrived on is what separates the panel from the public site.
auto is_panel_listener(const drogon::HttpRequestPtr& request, std::uint16_t panel_port) -> bool {
  return request->localAddr().toPort() == panel_port;
}

auto render_home(const std::shared_ptr<Panel>& panel, db::connection& database,
                 const drogon::HttpRequestPtr& request, const Account& account,
                 std::string_view notice, std::string_view message, drogon::HttpStatusCode status)
    -> drogon::HttpResponsePtr {
  const auto learners = read_learner_roster(database);
  if (!learners) {
    return text_response(learners.error().message, drogon::k500InternalServerError);
  }
  const auto admin_handle = read_admin_handle(database, account.id);
  if (!admin_handle) {
    return text_response(admin_handle.error().message, drogon::k500InternalServerError);
  }
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto roles = read_roles(database);
  if (!roles) {
    return text_response(roles.error().message, drogon::k500InternalServerError);
  }
  const auto administrators = read_administrators(database);
  if (!administrators) {
    return text_response(administrators.error().message, drogon::k500InternalServerError);
  }
  const auto home = PanelHome{.admin_handle = *admin_handle,
                              .csrf_token = panel->tokens->token_for(session_id),
                              .notice = std::string{notice},
                              .message = std::string{message},
                              .learners = *learners,
                              .roles = *roles,
                              .administrators = *administrators};
  const auto locale = choose_locale(request->getParameter("lang"),
                                    request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(panel->template_root, "admin_home.html",
                                panel_model(locale, site_name_of(*panel->store), home,
                                            site_tagline_of(*panel->store),
                                            site_base_url_of(*panel->store),
                                            site_contact_email_of(*panel->store)));
  if (!page) {
    return text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError);
  }
  return html_response(*page, status);
}

auto handle_home(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                 Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto account = account_of_session(database, request->getCookie(std::string{SESSION_COOKIE}));
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::user_read);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  callback(render_home(panel, database, request, *account,
                       request->getParameter(std::string{DONE_PARAMETER}), {}, drogon::k200OK));
}

/// The authoring form: the types the database holds, and the fields of the one the request names. A request
/// that names no type gets the list, which is what makes the page usable before anything is chosen.
auto handle_task_form(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                      Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  // Rendering the page is gated the same way the save is, so a link cannot lead an administrator to a wall of
  // 403s: the authority is checked in the action, this check only decides whether to draw the form.
  const auto permitted =
      authorize(database, account->kind, account->id, Capability::content_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto types = read_task_types(database);
  if (!types) {
    callback(text_response(types.error().message, drogon::k500InternalServerError));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"),
                                    request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(
      panel->template_root, "admin_task_form.html",
      task_form_model(locale, site_name_of(*panel->store),
                      TaskForm{.csrf_token = panel->tokens->token_for(session_id),
                               .notice = request->getParameter("done"),
                               .message = {},
                               .types = *types,
                               .selected_type = request->getParameter("type_id")},
                      site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                      site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

/// One artefact a file-kind field names: the object's key, and the digest its row records (ADR 0027 §5).
struct FieldArtefact {
  std::string object_key;
  std::string digest;
};

/// The task's type and version, which decide what its fields mean.
struct TaskIdentity {
  std::string type_id;
  std::int64_t version{0};
};

auto task_identity_of(db::connection& database, const std::string& task_id) -> TaskIdentity {
  auto identity = TaskIdentity{};
  for (const auto& row : database(sqlpp::select(db::tasks.taskType, db::tasks.version)
                                      .from(db::tasks)
                                      .where(db::tasks.id == task_id))) {
    identity.type_id = row.taskType.has_value() ? std::string{*row.taskType} : std::string{};
    identity.version = row.version;
  }
  return identity;
}

auto field_kind_of(db::connection& database, const TaskIdentity& task, const std::string& field_key)
    -> std::string {
  for (const auto& row : database(sqlpp::select(db::taskFieldDefs.kind)
                                      .from(db::taskFieldDefs)
                                      .where(db::taskFieldDefs.taskTypeId == task.type_id &&
                                             db::taskFieldDefs.key == field_key))) {
    return std::string{row.kind};
  }
  return {};
}

/// The JSON text a task's field holds, or nothing when the draft never filled it.
auto stored_field_value(db::connection& database, const TaskIdentity& task, const std::string& task_id,
                        const std::string& field_key) -> std::optional<std::string> {
  auto stored = std::optional<std::string>{};
  for (const auto& row : database(sqlpp::select(db::taskFieldValues.value)
                                      .from(db::taskFieldValues)
                                      .where(db::taskFieldValues.taskId == task_id &&
                                             db::taskFieldValues.taskVersion == task.version &&
                                             db::taskFieldValues.fieldKey == field_key))) {
    stored = std::string{row.value};
  }
  return stored;
}

/// The artefact a file-kind field names, or nothing when the field is not a file the store can serve.
///
/// A field that is a file must hold an artefact id, so a stored key is refused here by name rather than read as
/// one: the old reading and the record cannot both be true, and a reader that guessed would serve the wrong
/// object or nothing at all.
auto field_artefact_of(db::connection& database, const std::string& task_id,
                       const std::string& field_key) -> Result<std::optional<FieldArtefact>> {
  const auto task = task_identity_of(database, task_id);
  if (task.type_id.empty() || field_kind_of(database, task, field_key) != "file") {
    return std::optional<FieldArtefact>{};
  }
  const auto stored = stored_field_value(database, task, task_id, field_key);
  if (!stored) {
    return std::optional<FieldArtefact>{};
  }
  const auto value = nlohmann::json::parse(*stored, nullptr, false);
  if (value.is_discarded() || !value.is_number_integer() || value.get<std::int64_t>() <= 0) {
    const auto advice = db::file_field_advice(database, field_key);
    if (!advice) {
      return std::unexpected(advice.error());
    }
    return std::unexpected(Error::make(ErrorCode::conflict, *advice));
  }
  const auto artefact_id = value.get<std::int64_t>();
  for (const auto& row : database(sqlpp::select(db::generationArtefacts.objectKey,
                                               db::generationArtefacts.digest)
                                      .from(db::generationArtefacts)
                                      .where(db::generationArtefacts.id == artefact_id))) {
    if (row.objectKey.has_value()) {
      return std::optional<FieldArtefact>{
          FieldArtefact{.object_key = std::string{*row.objectKey}, .digest = std::string{row.digest}}};
    }
    break;
  }
  const auto advice = db::file_field_unknown_artefact(database, field_key, artefact_id);
  if (!advice) {
    return std::unexpected(advice.error());
  }
  return std::unexpected(Error::make(ErrorCode::not_found, *advice));
}

/// Serves the bytes of one file-kind field of one task: the field's artefact id is resolved to the object's key
/// and digest, and the bytes are checked against that digest before they are sent. An artefact whose object the
/// store does not hold is a 502 that names the key: a page served with empty bytes in its place would be the
/// defect ADR 0023 exists to prevent.
auto handle_task_object(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                        Callback&& callback, std::string_view task_id, std::string_view field_key)
    -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto account = account_of_session(database, request->getCookie(std::string{SESSION_COOKIE}));
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::content_read);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto artefact = field_artefact_of(database, std::string{task_id}, std::string{field_key});
  if (!artefact) {
    callback(text_response(artefact.error().message, status_of(artefact.error().code)));
    return;
  }
  if (!artefact->has_value()) {
    callback(text_response("no object field " + std::string{field_key} + " on task " +
                               std::string{task_id},
                           drogon::k404NotFound));
    return;
  }
  const auto& key = (*artefact)->object_key;
  const auto store = cms::store::make_store(panel->store_config);
  if (!store) {
    callback(text_response("the object " + key + " cannot be read: " + store.error().message,
                           drogon::k502BadGateway));
    return;
  }
  const auto bytes = (*store)->read_verified(key, (*artefact)->digest);
  if (!bytes) {
    callback(text_response(bytes.error().message, drogon::k502BadGateway));
    return;
  }
  auto response = drogon::HttpResponse::newHttpResponse();
  response->setStatusCode(drogon::k200OK);
  response->setContentTypeCode(drogon::CT_TEXT_PLAIN);
  response->setBody(*bytes);
  callback(response);
}

auto handle_post(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                 Callback&& callback, PanelAction action) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty() || account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  if (!panel->tokens->is_token_for(session_id, form_field(request->body(), CSRF_FIELD))) {
    callback(text_response(std::string{CSRF_REFUSED_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto settings = panel->store->load();
  if (settings == nullptr) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  const auto actor = Actor{.kind = account->kind, .id = account->id};
  const auto outcome = perform_panel_action(database, *settings, actor, action, request->body());
  if (!outcome) {
    if (action == PanelAction::publish_task || action == PanelAction::approve_task ||
        action == PanelAction::close_account) {
      const auto locale = choose_locale(request->getParameter("lang"),
                                        request->getHeader("accept-language"),
                                        site_locale_default_of(*panel->store),
                                        site_locales_of(*panel->store));
      const auto form = PanelActionForm{.csrf_token = panel->tokens->token_for(session_id),
                                        .notice = {},
                                        .message = outcome.error().message};
      const auto template_name = action == PanelAction::publish_task
                                     ? "admin_publish.html"
                                     : action == PanelAction::approve_task
                                           ? "admin_approve_task.html"
                                           : "admin_close_account.html";
      const auto model = action == PanelAction::publish_task
                             ? publish_model(locale, site_name_of(*panel->store), form,
                                             site_tagline_of(*panel->store),
                                             site_base_url_of(*panel->store),
                                             site_contact_email_of(*panel->store))
                             : action == PanelAction::approve_task
                                   ? approve_task_model(locale, site_name_of(*panel->store), form,
                                                        site_tagline_of(*panel->store),
                                                        site_base_url_of(*panel->store),
                                                        site_contact_email_of(*panel->store))
                                   : close_account_model(locale, site_name_of(*panel->store), form,
                                                         site_tagline_of(*panel->store),
                                                         site_base_url_of(*panel->store),
                                                         site_contact_email_of(*panel->store));
      const auto page = render_page(panel->template_root, template_name, model);
      if (!page) {
        callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
        return;
      }
      callback(html_response(*page, status_of(outcome.error().code)));
      return;
    }
    callback(render_home(panel, database, request, *account, {}, outcome.error().message,
                         status_of(outcome.error().code)));
    return;
  }
  const auto target = action == PanelAction::publish_task
                          ? PUBLISH_PATH
                          : action == PanelAction::approve_task
                                ? APPROVE_TASK_PATH
                                : action == PanelAction::close_account
                                      ? CLOSE_ACCOUNT_PATH
                                      : HOME_PATH;
  callback(redirect(std::string{target} + "?done=" + std::string{done_code(action)}));
}

}  // namespace

// ---- models: a record an operator adds and picks (ADR 0055) ----

constexpr std::string_view MODELS_PATH = "/admin/models";
constexpr std::string_view MODEL_ADD = "add";
constexpr std::string_view MODEL_ENABLE = "enable";
constexpr std::string_view MODEL_DISABLE = "disable";
constexpr std::string_view MODEL_DEFAULT = "default";
constexpr std::string_view MODEL_PROTOCOL_OPENAI = "openai_chat";

struct ModelRow {
  std::string name;
  std::string base_url;
  std::string protocol;
  std::string model_id;
  bool enabled{false};
  bool is_default{false};
};

/// @return Every record, the default first, so the page shows what the worker would read at the top.
auto read_models(db::connection& database) -> std::vector<ModelRow> {
  auto rows = std::vector<ModelRow>{};
  for (const auto& row : database(sqlpp::select(db::models.name, db::models.baseUrl, db::models.protocol,
                                                db::models.modelId, db::models.enabled, db::models.isDefault)
                                      .from(db::models)
                                      .order_by(db::models.isDefault.desc(), db::models.name.asc()))) {
    rows.push_back(ModelRow{.name = std::string{row.name},
                            .base_url = std::string{row.baseUrl},
                            .protocol = std::string{row.protocol},
                            .model_id = std::string{row.modelId},
                            .enabled = row.enabled,
                            .is_default = row.isDefault});
  }
  return rows;
}

/// @brief Writes one operator action, sealing a key the moment a record is added and naming the actor in the session.
///
/// The key never leaves this function as plain text: it is sealed by the deployment's key before the row exists, and the
/// table's own CHECK refuses anything that is not a seal (ADR 0054 §4, ADR 0055).
auto write_model(const std::shared_ptr<const db::connection_config>& config, std::string_view verb,
                 const drogon::HttpRequestPtr& request, const Account& account) -> Result<void> {
  try {
    auto transaction = cms::db::Transaction{*config->client};
    auto& database = transaction.connection();
    database.execute_text("SET LOCAL cms.actor_kind = 'admin'", {});
    database.execute_text("SET LOCAL cms.actor_id = '" + account.id + "'", {});
    const auto name = request->getParameter("model");
    if (verb == MODEL_ADD) {
      const auto key = request->getParameter("key");
      const auto sealer = cms::seal::sealer();
      if (!sealer) {
        return std::unexpected(sealer.error());
      }
      const auto sealed = sealer->seal(key);
      if (!sealed) {
        return std::unexpected(sealed.error());
      }
      const auto make_default = request->getParameter("is_default") == "true";
      if (make_default) {
        database.execute_text("UPDATE models SET is_default = false WHERE is_default", {});
      }
      database.execute_text(
          "INSERT INTO models (name, base_url, protocol, model_id, sealed_key, enabled, is_default, actor_kind) "
          "VALUES ($1, $2, $3, $4, $5, true, $6, 'admin')",
          {request->getParameter("name"), request->getParameter("base_url"),
           request->getParameter("protocol"), request->getParameter("model_id"), *sealed, make_default});
    } else if (verb == MODEL_ENABLE || verb == MODEL_DISABLE) {
      database.execute_text("UPDATE models SET enabled = $1 WHERE name = $2",
                            {verb == MODEL_ENABLE, name});
    } else if (verb == MODEL_DEFAULT) {
      database.execute_text("UPDATE models SET is_default = false WHERE is_default", {});
      database.execute_text("UPDATE models SET is_default = true, enabled = true WHERE name = $1", {name});
    } else {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "the form asked for \"" + std::string{verb} + "\", which is not an action"));
    }
    transaction.commit();
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, error.what()));
  }
  return {};
}

auto models_model(const Locale& locale, std::string_view site_name, const std::vector<ModelRow>& rows,
                  std::string_view csrf_token, std::string_view notice,
                  std::string_view site_tagline, std::string_view site_base_url,
                  std::string_view site_contact_email) -> nlohmann::json {
  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/admin/models";
  data["has_canonical"] = !site_base_url.empty();
  data["title"] = "Models";
  data["lede"] = "The model the worker calls: one record is the enabled default.";
  data["list_title"] = "Records";
  data["add_title"] = "Add a model";
  data["name_label"] = "Name";
  data["address_label"] = "Base address";
  data["protocol_label"] = "Protocol";
  data["model_label"] = "Model id";
  data["key_label"] = "Key";
  data["key_hint"] = "Stored sealed; it is never shown again.";
  data["state_label"] = "State";
  data["enabled_label"] = "enabled";
  data["disabled_label"] = "disabled";
  data["default_label"] = "default";
  data["enable_label"] = "Enable";
  data["disable_label"] = "Disable";
  data["pick_label"] = "Make default";
  data["make_default_label"] = "Make it the default";
  data["add_label"] = "Add record";
  data["empty_label"] = "No model record yet: the worker refuses until one exists.";
  data["action"] = std::string{MODELS_PATH};
  data["csrf_token"] = std::string{csrf_token};
  data["has_notice"] = !notice.empty();
  data["notice"] = std::string{notice};
  data["has_no_models"] = rows.empty();
  data["protocols"] = nlohmann::json::array({std::string{MODEL_PROTOCOL_OPENAI}});
  data["models"] = nlohmann::json::array();
  for (const auto& row : rows) {
    data["models"].push_back({{"name", row.name},
                              {"base_url", row.base_url},
                              {"protocol", row.protocol},
                              {"model_id", row.model_id},
                              {"enabled", row.enabled},
                              {"is_default", row.is_default}});
  }
  return data;
}

auto handle_generation_stream(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                             Callback&& callback, const std::string& job_id) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty() || account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::generation_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto job = read_generation_job(database, job_id);
  if (!job) {
    callback(text_response("no job " + job_id, drogon::k404NotFound));
    return;
  }
  const auto payload = generation_stream_payload(*job);
  auto response = drogon::HttpResponse::newAsyncStreamResponse(
      [payload](drogon::ResponseStreamPtr stream) {
        if (!stream) {
          return;
        }
        stream->send(payload);
        stream->close();
      },
      true);
  response->addHeader("Content-Type", "text/event-stream");
  response->addHeader("Cache-Control", "no-cache");
  response->addHeader("X-Accel-Buffering", "no");
  callback(response);
}

auto handle_generation(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                      Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::generation_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(panel->template_root, "admin_generate.html",
                                generation_model(locale, site_name_of(*panel->store),
                                                 read_generation_jobs(database, 20),
                                                 panel->tokens->token_for(session_id),
                                                 site_tagline_of(*panel->store),
                                                 site_base_url_of(*panel->store),
                                                 site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_models(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                   Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::settings_read);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(panel->template_root, "admin_models.html",
                                models_model(locale, site_name_of(*panel->store), read_models(database),
                                             panel->tokens->token_for(session_id),
                                             request->getParameter(std::string{DONE_PARAMETER}),
                                             site_tagline_of(*panel->store),
                                             site_base_url_of(*panel->store),
                                             site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_models_post(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                        Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (!panel->tokens->is_token_for(session_id, request->getParameter(std::string{CSRF_FIELD}))) {
    callback(text_response(std::string{CSRF_REFUSED_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::settings_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto written = write_model(panel->database_config, request->getParameter("verb"), request, *account);
  if (!written) {
    callback(text_response(written.error().message, status_of(written.error().code)));
    return;
  }
  callback(redirect(MODELS_PATH));
}

auto handle_organisations(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                          Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  // Rendering the page is gated the same way the save is: the form is only a wall of 403s for an account
  // that cannot add a school.
  const auto permitted = authorize(database, account->kind, account->id, Capability::user_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto organisations = read_organisations(database);
  if (!organisations) {
    callback(text_response(organisations.error().message, drogon::k500InternalServerError));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(panel->template_root, "admin_orgs.html",
                                organisations_model(locale, site_name_of(*panel->store), *organisations,
                                                    panel->tokens->token_for(session_id),
                                                    site_tagline_of(*panel->store),
                                                    site_base_url_of(*panel->store),
                                                    site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_organisations_post(const std::shared_ptr<Panel>& panel,
                               const drogon::HttpRequestPtr& request, Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  if (!panel->tokens->is_token_for(session_id, form_field(request->body(), CSRF_FIELD))) {
    callback(text_response(std::string{CSRF_REFUSED_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto settings = panel->store->load();
  if (settings == nullptr) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  const auto actor = Actor{.kind = account->kind, .id = account->id};
  const auto outcome = perform_panel_action(database, *settings, actor,
                                            PanelAction::create_organisation, request->body());
  if (!outcome) {
    callback(text_response(outcome.error().message, status_of(outcome.error().code)));
    return;
  }
  callback(redirect(ORGANISATIONS_PATH));
}
auto handle_publish_page(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                         Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::content_publish);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(
      panel->template_root, "admin_publish.html",
      publish_model(locale, site_name_of(*panel->store),
                    PanelActionForm{.csrf_token = panel->tokens->token_for(session_id),
                                    .notice = request->getParameter(std::string{DONE_PARAMETER}),
                                    .message = {}},
                    site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                    site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_approve_task_page(const std::shared_ptr<Panel>& panel,
                              const drogon::HttpRequestPtr& request, Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::user_approve);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(
      panel->template_root, "admin_approve_task.html",
      approve_task_model(locale, site_name_of(*panel->store),
                         PanelActionForm{.csrf_token = panel->tokens->token_for(session_id),
                                         .notice = request->getParameter(std::string{DONE_PARAMETER}),
                                         .message = {}},
                         site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                         site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_close_account_page(const std::shared_ptr<Panel>& panel,
                               const drogon::HttpRequestPtr& request, Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  auto database = db::connection{panel->database_config};
  const auto session_id = request->getCookie(std::string{SESSION_COOKIE});
  const auto account = account_of_session(database, session_id);
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(redirect(SIGN_IN_PATH));
    return;
  }
  if (account->kind != ADMIN_KIND) {
    callback(text_response(std::string{ADMIN_ONLY_BODY}, drogon::k403Forbidden));
    return;
  }
  const auto permitted = authorize(database, account->kind, account->id, Capability::user_write);
  if (!permitted) {
    callback(text_response(permitted.error().message, status_of(permitted.error().code)));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto page = render_page(
      panel->template_root, "admin_close_account.html",
      close_account_model(locale, site_name_of(*panel->store),
                          PanelActionForm{.csrf_token = panel->tokens->token_for(session_id),
                                          .notice = request->getParameter(std::string{DONE_PARAMETER}),
                                          .message = {}},
                          site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                          site_contact_email_of(*panel->store)));
  if (!page) {
    callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
    return;
  }
  callback(html_response(*page));
}

auto handle_comparisons(const std::shared_ptr<Panel>& panel, const drogon::HttpRequestPtr& request,
                        Callback&& callback) -> void {
  if (!is_panel_listener(request, panel->panel_port)) {
    callback(text_response(std::string{NO_PAGE_BODY}, drogon::k404NotFound));
    return;
  }
  const auto wants_json =
      request->getParameter("format") == "json" ||
      request->getHeader("accept").find("application/json") != std::string::npos;
  auto database = db::connection{panel->database_config};
  const auto account = account_of_session(database, request->getCookie(std::string{SESSION_COOKIE}));
  if (!account) {
    callback(text_response(account.error().message, drogon::k500InternalServerError));
    return;
  }
  if (account->empty()) {
    callback(wants_json ? text_response(std::string{"no session"}, drogon::k401Unauthorized)
                        : redirect(SIGN_IN_PATH));
    return;
  }
  const auto locale = choose_locale(request->getParameter("lang"), request->getHeader("accept-language"),
                                    site_locale_default_of(*panel->store),
                                    site_locales_of(*panel->store));
  const auto classroom = request->getParameter("classroom");
  const auto task = request->getParameter("task");
  const auto version_text = request->getParameter("version");
  if (!wants_json && classroom.empty() && task.empty() && version_text.empty()) {
    const auto rendered = render_page(
        panel->template_root, "admin_comparisons.html",
        comparisons_model(locale, site_name_of(*panel->store), ComparisonPage{},
                          site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                          site_contact_email_of(*panel->store)));
    if (!rendered) {
      callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
      return;
    }
    callback(html_response(*rendered));
    return;
  }
  auto version = 0LL;
  try {
    version = std::stoll(version_text);
  } catch (...) {
    if (wants_json) {
      callback(text_response(std::string{"version is not a number"}, drogon::k400BadRequest));
      return;
    }
    const auto rendered = render_page(
        panel->template_root, "admin_comparisons.html",
        comparisons_model(locale, site_name_of(*panel->store),
                          ComparisonPage{.classroom = classroom,
                                         .task = task,
                                         .version = version_text,
                                         .has_query = true,
                                         .error_message = "version is not a number",
                                         .pairs = {}},
                          site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                          site_contact_email_of(*panel->store)));
    if (!rendered) {
      callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
      return;
    }
    callback(html_response(*rendered, drogon::k400BadRequest));
    return;
  }
  const auto actor = Actor{.kind = account->kind, .id = account->id};
  const auto rows = comparisons_in(database, actor, classroom, task, version);
  if (!rows) {
    if (wants_json) {
      callback(text_response(rows.error().message, drogon::k403Forbidden));
      return;
    }
    const auto rendered = render_page(
        panel->template_root, "admin_comparisons.html",
        comparisons_model(locale, site_name_of(*panel->store),
                          ComparisonPage{.classroom = classroom,
                                         .task = task,
                                         .version = version_text,
                                         .has_query = true,
                                         .error_message = rows.error().message,
                                         .pairs = {}},
                          site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                          site_contact_email_of(*panel->store)));
    if (!rendered) {
      callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
      return;
    }
    callback(html_response(*rendered, drogon::k403Forbidden));
    return;
  }
  if (!wants_json) {
    const auto rendered = render_page(
        panel->template_root, "admin_comparisons.html",
        comparisons_model(locale, site_name_of(*panel->store),
                          ComparisonPage{.classroom = classroom,
                                         .task = task,
                                         .version = version_text,
                                         .has_query = true,
                                         .error_message = {},
                                         .pairs = *rows},
                          site_tagline_of(*panel->store), site_base_url_of(*panel->store),
                          site_contact_email_of(*panel->store)));
    if (!rendered) {
      callback(text_response(std::string{INTERNAL_ERROR_BODY}, drogon::k500InternalServerError));
      return;
    }
    callback(html_response(*rendered));
    return;
  }
  auto body = std::string{"["};
  for (const auto& row : *rows) {
    if (body.size() > 1) {
      body += ',';
    }
    body += "{\"left\":\"" + row.left_submission + "\",\"right\":\"" + row.right_submission +
            "\",\"window\":" + std::to_string(row.token_window) + ",\"shared\":" +
            std::to_string(row.shared) + ",\"smaller\":" + std::to_string(row.smaller) + "}";
  }
  body += ']';
  callback(json_response(std::move(body)));
}


auto register_admin_routes(const std::shared_ptr<const db::connection_config>& database_config,
                           const std::shared_ptr<SettingsStore>& store,
                           std::string_view template_root, std::uint16_t panel_port,
                           const store::StoreConfig& store_config) -> void {
  auto panel = std::make_shared<Panel>(Panel{.database_config = database_config,
                                             .store = store,
                                             .tokens = std::make_shared<CsrfTokens>(),
                                             .template_root = std::string{template_root},
                                             .panel_port = panel_port,
                                             .store_config = store_config});
  auto& app = drogon::app();
  app.registerHandler(
      std::string{HOME_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_home(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      "/admin/comparisons",
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_comparisons(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      "/admin/tasks/new",
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_task_form(panel, request, std::move(callback));
      },
      {drogon::Get});

  const auto post = [&app, panel](std::string_view path, PanelAction action) {
    app.registerHandler(
        std::string{path},
        [panel, action](const drogon::HttpRequestPtr& request, Callback&& callback) {
          handle_post(panel, request, std::move(callback), action);
        },
        {drogon::Post});
  };
  post("/admin/create-learner", PanelAction::create_learner);
  post("/admin/generate", PanelAction::create_generation_job);
  post("/admin/publish", PanelAction::publish_task);
  post("/admin/approve-task", PanelAction::approve_task);
  post("/admin/create-admin", PanelAction::create_admin);
  post("/admin/approve", PanelAction::approve);
  post("/admin/revoke-admin", PanelAction::revoke_admin);
  post("/admin/close-account", PanelAction::close_account);
  post("/admin/issue-verification", PanelAction::issue_verification);
  post("/admin/grant-role", PanelAction::grant_role);
  post("/admin/tasks/new", PanelAction::save_task_draft);
  app.registerHandler(
      std::string{PUBLISH_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_publish_page(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      std::string{APPROVE_TASK_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_approve_task_page(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      std::string{CLOSE_ACCOUNT_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_close_account_page(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      "/admin/generate",
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_generation(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      "/admin/generate/{}/stream",
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback, const std::string& job_id) {
        handle_generation_stream(panel, request, std::move(callback), job_id);
      },
      {drogon::Get});
  app.registerHandler(
      std::string{MODELS_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_models(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      std::string{MODELS_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_models_post(panel, request, std::move(callback));
      },
      {drogon::Post});
  app.registerHandler(
      std::string{ORGANISATIONS_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_organisations(panel, request, std::move(callback));
      },
      {drogon::Get});
  app.registerHandler(
      std::string{ORGANISATIONS_PATH},
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback) {
        handle_organisations_post(panel, request, std::move(callback));
      },
      {drogon::Post});
  app.registerHandler(
      "/admin/tasks/{}/field/{}",
      [panel](const drogon::HttpRequestPtr& request, Callback&& callback,
              const std::string& task_id, const std::string& field_key) {
        handle_task_object(panel, request, std::move(callback), task_id, field_key);
      },
      {drogon::Get});
}

}  // namespace cms::api

