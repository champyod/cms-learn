#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include <drogon/drogon.h>

#include <cms/api/accounts.hpp>
#include <cms/api/admin_routes.hpp>
#include <cms/api/admin_socket.hpp>
#include <cms/api/auth_routes.hpp>
#include <cms/api/submissions.hpp>
#include <cms/api/authorize.hpp>
#include <cms/api/form_body.hpp>
#include <cms/api/host_config.hpp>
#include <cms/api/http.hpp>
#include <cms/api/page_routes.hpp>
#include <cms/api/progress_routes.hpp>
#include <cms/api/request_metrics.hpp>
#include <cms/api/route_text.hpp>
#include <cms/api/settings_page.hpp>
#include <cms/api/settings_region.hpp>
#include <cms/api/settings_region_route.hpp>
#include <cms/api/settings_route.hpp>
#include <cms/api/settings_source.hpp>
#include <cms/api/settings_view.hpp>
#include <cms/api/settings_watcher.hpp>
#include <cms/api/settings_write.hpp>
#include <cms/api/submissions.hpp>
#include <cms/api/approval.hpp>
#include <cms/api/task_view.hpp>
#include <cms/api/verdict_routes.hpp>
#include <cms/api/web.hpp>
#include <cms/capability.hpp>
#include <cms/db/connection.hpp>
#include <cms/settings_read.hpp>
#include <cms/settings_snapshot.hpp>

namespace {

constexpr std::size_t DATABASE_CONNECTIONS = 4;
/// The backstop for a notification that never arrived. A policy value, named rather than inlined.
constexpr unsigned SETTINGS_POLL_SECONDS = 30;
// The request attribute the two advices pass the arrival moment through.
constexpr std::string_view REQUEST_START_ATTRIBUTE = "cms_request_start";

auto fail(std::string_view message) -> int {
  try {
    std::println(stderr, "cms-api: {}", message);
  } catch (...) {
    // The failure path must never itself fail. std::println can throw format_error, and this is called
    // from the catch block in main, so a broken format falls back to a write that cannot throw.
    constexpr std::string_view PREFIX = "cms-api: ";
    std::fwrite(PREFIX.data(), 1, PREFIX.size(), stderr);
    std::fwrite(message.data(), 1, message.size(), stderr);
    std::fputc('\n', stderr);
  }
  return 1;
}

auto load_from_environment() -> cms::Result<cms::api::HostConfig> {
  const auto* path = std::getenv("CMSLEARN_HOST_FILE");
  if (path == nullptr || std::strlen(path) == 0) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument,
        "CMSLEARN_HOST_FILE is not set; this service takes every fact from the file it names"));
  }
  return cms::api::load_host_config(path);
}

using cms::api::text_response;

auto register_routes(const std::shared_ptr<cms::SettingsStore>& store,
                     const std::shared_ptr<const cms::db::connection_config>& database_config,
                     const std::vector<cms::api::CatalogueEntry>& catalogue,
                     const std::shared_ptr<const cms::api::SettingsView>& view,
                     const std::shared_ptr<cms::api::RequestMetrics>& metrics) -> void {
  auto& app = drogon::app();

  app.registerHandler(
      "/healthz",
      [store](const drogon::HttpRequestPtr&,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        callback(text_response("ok settings-version=" + std::to_string(store->version()) + "\n"));
      },
      {drogon::Get});

  // A page that violates the policy the edge sets is a defect the browser reports and nothing else
  // records, so the count is the one durable trace an operator can alert on without storing the report
  // itself — which would let any client fill the database by rendering a broken page.
  static std::atomic<std::uint64_t> csp_reports{0};

  app.registerHandler(
      "/csp-report",
      [](const drogon::HttpRequestPtr&,
         std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        ++csp_reports;
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setStatusCode(drogon::k204NoContent);
        callback(response);
      },
      {drogon::Post});

  app.registerHandler(
      "/metrics",
      [store, database_config, metrics](const drogon::HttpRequestPtr&,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto body = std::string{};
        body += "# HELP cms_learn_settings_version The settings row version this process holds.\n";
        body += "# TYPE cms_learn_settings_version gauge\n";
        body += "cms_learn_settings_version " + std::to_string(store->version()) + "\n";
        // A scrape target answers even when a subsystem it reports on cannot be read: an unreadable
        // queue is an unknown value (NaN), not a failed scrape that hides the outage.
        const auto queue = cms::api::judge_queue(database_config);
        const auto depth = queue ? std::to_string(queue->pending) : std::string{"NaN"};
        const auto oldest = queue ? std::to_string(queue->oldest_waiting_seconds) : std::string{"NaN"};
        body += "# HELP cms_learn_judge_queue_depth Submissions waiting for a verdict.\n";
        body += "# TYPE cms_learn_judge_queue_depth gauge\n";
        body += "cms_learn_judge_queue_depth " + depth + "\n";
        body += "# HELP cms_learn_judge_oldest_waiting_seconds How long the oldest waiting submission has waited.\n";
        body += "# TYPE cms_learn_judge_oldest_waiting_seconds gauge\n";
        body += "cms_learn_judge_oldest_waiting_seconds " + oldest + "\n";
        body += "# HELP cms_learn_csp_reports_total Reports the browser sent for a page that broke the policy.\n";
        body += "# TYPE cms_learn_csp_reports_total counter\n";
        body += "cms_learn_csp_reports_total " + std::to_string(csp_reports.load()) + "\n";
        body += metrics->render();
        callback(text_response(std::move(body)));
      },
      {drogon::Get});

  // The task page posts here. The account comes from the session cookie, never from the body, so a client
  // cannot submit as somebody else by editing a form field. The audience is composed from that same cookie,
  // so a task hidden from the viewer is refused by the insert rather than by a check the handler could miss.
  app.registerHandler(
      "/tasks/{}/submit",
      [store, database_config](const drogon::HttpRequestPtr& request,
                               std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                               std::string_view task_id) {
        auto database = cms::db::connection{database_config};
        const auto viewer = cms::api::task_viewer(database, request->getCookie("cms_session"));
        if (!viewer) {
          if (viewer.error().code == cms::ErrorCode::permission_denied) {
            callback(text_response("no live session; sign in before submitting",
                                   drogon::k400BadRequest));
          } else {
            callback(text_response(std::string{cms::api::INTERNAL_ERROR_BODY},
                                   drogon::k500InternalServerError));
          }
          return;
        }
        const auto settings = store->load();
        if (settings == nullptr) {
          callback(text_response(std::string{cms::api::INTERNAL_ERROR_BODY},
                                 drogon::k500InternalServerError));
          return;
        }
        const auto submitted =
            cms::api::submit_solution(database, request->getCookie("cms_session"), task_id,
                                      cms::api::form_field(request->body(), "source"),
                                      viewer->audience,
                                      cms::api::generated_task_needs_approval(*settings));

        if (!submitted) {
          callback(text_response(submitted.error().message, drogon::k400BadRequest));
          return;
        }
        const auto location = std::string{"/tasks/"}.append(task_id);
        callback(drogon::HttpResponse::newRedirectionResponse(location, drogon::k303SeeOther));
      },
      {drogon::Post});

  // The settings page posts every field it renders. The account comes from the session cookie, so a client
  // cannot write settings as somebody else by editing a field.
  app.registerHandler(
      "/settings",
      [store, view, database_config, catalogue](const drogon::HttpRequestPtr& request,
                                                std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
        auto database = cms::db::connection{database_config};
        const auto principal =
            cms::api::account_of_session(database, request->getCookie("cms_session"));
        if (!principal) {
          callback(text_response(principal.error().message, drogon::k500InternalServerError));
          return;
        }
        if (principal->empty()) {
          callback(text_response("no live session; sign in before changing settings",
                                 drogon::k403Forbidden));
          return;
        }
        const auto permitted = cms::api::authorize(database, principal->kind, principal->id,
                                                   cms::Capability::settings_write);
        if (!permitted) {
          callback(text_response(permitted.error().message, drogon::k403Forbidden));
          return;
        }
        const auto changes = cms::api::setting_changes(request->body(), catalogue);
        // Writing a secret is a second authority: the catalogue says which keys hold one, so this is the
        // only place that answers "may this account change this key".
        if (cms::api::writes_a_secret(catalogue, changes)) {
          const auto secret_permitted = cms::api::authorize(
              database, principal->kind, principal->id, cms::Capability::settings_secret_write);
          if (!secret_permitted) {
            callback(text_response(secret_permitted.error().message, drogon::k403Forbidden));
            return;
          }
        }
        const auto writer = cms::api::Actor{.kind = principal->kind, .id = principal->id};
        const auto written = cms::api::commit_settings(database_config, catalogue, changes, writer);
        if (!written) {
          callback(text_response(written.error().message, drogon::k400BadRequest));
          return;
        }
        // The write is committed, so the snapshot this process holds is stale. Publishing the rows the transaction
        // left is what makes the change reach the running service now rather than at the next poll.
        const auto republished = cms::api::load_settings(database);
        if (republished) {
          store->publish(*republished);
        }

        // A fragment request asks for the one region the change touched: the shell around it is already on the
        // reader's screen, so answering with it again would cost a page and repaint everything.
        if (cms::api::is_region_request(request->getHeader("hx-request"))) {
          const auto locale = cms::api::choose_locale(request->getParameter("lang"),
                                                      request->getHeader("accept-language"),
                                                      cms::api::site_locale_default_of(*store),
                                                      cms::api::site_locales_of(*store));
          callback(cms::api::settings_region_response(*store, *view, locale,
                                                      cms::api::touched_group(changes)));
          return;
        }
        callback(drogon::HttpResponse::newRedirectionResponse("/settings", drogon::k303SeeOther));
      },
      {drogon::Post});
}

/// Serves the published assets. One route covers the whole tree, and the path it names is resolved before
/// it is compared with the root, so a request that leaves the tree is refused instead of read.
auto register_asset_route(std::string_view static_root) -> void {
  drogon::app().registerHandlerViaRegex(
      "/static/(.*)",
      [static_root = std::string{static_root}](
          const drogon::HttpRequestPtr&,
          std::function<void(const drogon::HttpResponsePtr&)>&& callback,
          std::string_view relative) {
        const auto file = cms::api::static_file(static_root, relative);
        if (!file) {
          callback(text_response("no such asset\n", drogon::k404NotFound));
          return;
        }
        callback(drogon::HttpResponse::newFileResponse(*file));
      },
      {drogon::Get});
}

/// Runs the service once. Kept separate from main so an exception during startup is reported like any
/// other refusal rather than escaping as std::terminate.
auto run() -> int {
  const auto config = load_from_environment();
  if (!config) {
    return fail(config.error().message);
  }

  const auto client =
      drogon::orm::DbClient::newPgClient(config->database_url, DATABASE_CONNECTIONS);
  const auto database_config = std::make_shared<const cms::db::connection_config>(
      cms::db::connection_config{.client = client});
  auto database = cms::db::connection{database_config};

  const auto snapshot = cms::api::load_settings(database);
  if (!snapshot) {
    return fail(snapshot.error().message);
  }

  // The zone is the restart class this key declares: read once here, validated against the tz database, and
  // refused at startup by name rather than left to fail inside the first page that formats a date.
  const auto timezone = cms::setting_text(**snapshot, "site.timezone");
  const auto refusal = cms::api::key_refusal("site.timezone", timezone);
  if (!refusal.empty()) {
    return fail(refusal);
  }

  const auto catalogue = cms::api::load_catalogue(CMS_CATALOGUE_FILE);
  if (!catalogue) {
    return fail(catalogue.error().message);
  }

  // A fresh database has no administrator and no system identity, and the control socket refuses to start
  // without the identity. Each fact is ensured on its own before anything serves, so a stack comes up
  // without a hand-written row; a database that already holds an administrator is left untouched, and this
  // start says nothing about it.
  const auto first_handle = cms::api::bootstrap_handle(config->bootstrap_admin);
  if (!first_handle) {
    return fail(first_handle.error().message);
  }
  const auto first_run = cms::api::ensure_first_run(database, *first_handle);
  if (!first_run) {
    return fail(first_run.error().message);
  }
  if (*first_run) {
    std::println("cms-api: created the first administrator '{}'; it holds no password yet", *first_handle);
    // stdout is a file under docker, so the line would otherwise sit in the buffer until the process ends.
    std::fflush(stdout);
  }

  auto store = std::make_shared<cms::SettingsStore>(*snapshot);
  auto settings_view = std::make_shared<cms::api::SettingsView>(*catalogue);
  auto metrics = std::make_shared<cms::api::RequestMetrics>();
  register_routes(store, database_config, *catalogue, settings_view, metrics);
  cms::api::register_home_route(store, database_config, config->template_root);
  cms::api::register_curriculum_route(store, database_config, config->template_root);
  cms::api::register_policy_route(store, config->template_root);
  cms::api::register_task_route(store, database_config, config->template_root);
  cms::api::register_task_list_route(store, database_config, config->template_root);
  cms::api::register_level_route(database_config);
  cms::api::register_level_page_route(store, database_config, config->template_root);
  cms::api::register_progress_route(store, database_config, config->template_root, timezone);
  cms::api::register_settings_route(store, database_config, settings_view, config->template_root);
  cms::api::register_settings_region_route(store, database_config, settings_view);
  cms::api::register_auth_routes(store, database_config, config->template_root, config->tls_mode);
  // The panel is mounted only when the operator gave it a listener; an unconfigured feature is absent,
  // never merely hidden behind a check.
  const auto panel_port = config->panel_listen_port.empty()
                              ? std::uint16_t{0}
                              : static_cast<std::uint16_t>(std::stoi(config->panel_listen_port));
  if (panel_port != 0) {
    const auto store_config = cms::store::StoreConfig{
        .endpoint = config->s3_endpoint,
        .region = config->s3_region,
        .bucket = config->s3_bucket,
        .access_key_id = config->s3_access_key_id,
        .secret_access_key = config->s3_secret_access_key};
    cms::api::register_admin_routes(database_config, store, config->template_root, panel_port,
                                    store_config);
  }
  cms::api::register_verdict_route(database_config, config->database_url, store);
  register_asset_route(config->static_root);

  auto watcher = cms::api::SettingsWatcher{database, store, config->database_url,
                                           SETTINGS_POLL_SECONDS};
  watcher.start();

  const auto allowed_uid = static_cast<uid_t>(std::stoul(config->admin_uid));
  auto admin = cms::api::AdminSocket{config->admin_socket, allowed_uid, store, database_config,
                                     *catalogue};
  admin.start();

  auto& app = drogon::app();
  // The duration is measured where every request passes, so a route cannot forget to record itself.
  app.registerPreRoutingAdvice([metrics](const drogon::HttpRequestPtr& request) {
    request->getAttributes()->insert(std::string{REQUEST_START_ATTRIBUTE},
                                     std::chrono::steady_clock::now());
  });
  app.registerPostHandlingAdvice(
      [metrics](const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) {
        const auto start = request->getAttributes()->get<std::chrono::steady_clock::time_point>(
            std::string{REQUEST_START_ATTRIBUTE});
        const auto seconds =
            start == std::chrono::steady_clock::time_point{}
                ? 0.0
                : std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        metrics->observe(seconds, static_cast<int>(response->statusCode()));
      });
  // Maintenance mode answers every public request before any handler runs; the health, metrics,
  // report and asset paths and the admin listener stay reachable so the switch can be turned off.
  app.registerSyncAdvice(
      [store, template_root = config->template_root, panel_port](
          const drogon::HttpRequestPtr& request) -> drogon::HttpResponsePtr {
        const auto current = store->load();
        if (current == nullptr) {
          return nullptr;
        }
        if (!cms::setting_flag(*current, "site.maintenance_mode")) {
          return nullptr;
        }
        if (panel_port != 0 && request->localAddr().toPort() == panel_port) {
          return nullptr;
        }
        const auto path = request->path();
        if (path == "/healthz" || path == "/metrics" || path == "/csp-report" ||
            path.starts_with("/static/")) {
          return nullptr;
        }
        const auto locale = cms::api::choose_locale(
            request->getParameter("lang"), request->getHeader("accept-language"),
            cms::setting_text(*current, "site.locale_default"),
            cms::setting_text(*current, "site.locales"));
        const auto page = cms::api::render_page(
            template_root, "maintenance.html",
            cms::api::maintenance_model(locale, cms::api::site_name_of(*store),
                                        cms::setting_text(*current, "site.maintenance_message")));
        if (!page) {
          return text_response(std::string{cms::api::INTERNAL_ERROR_BODY},
                               drogon::k500InternalServerError);
        }
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setStatusCode(drogon::k503ServiceUnavailable);
        response->addHeader("Retry-After", "300");
        response->setContentTypeCode(drogon::CT_TEXT_HTML);
        response->setBody(*page);
        return response;
      });
  app.addListener(config->listen_address,
                  static_cast<std::uint16_t>(std::stoi(config->listen_port)));
  if (panel_port != 0) {
    app.addListener(config->panel_listen_address, panel_port);
  }
  app.run();
  return 0;
}

}  // namespace

int main() {
  try {
    return run();
  } catch (const std::exception& error) {
    return fail(error.what());
  } catch (...) {
    return fail("the service stopped on a failure that is not a std::exception");
  }
}
