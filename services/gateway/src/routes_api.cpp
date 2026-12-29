#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/api.hpp>
#include <cms/gateway/html.hpp>
#include <cms/gateway/json.hpp>
#include <cms/gateway/messages.hpp>

#include "routes_internal.hpp"

namespace cms::gateway::detail {
namespace {

bool is_method(const Request& request, std::string_view method) {
  return request.method == method;
}

Response method_not_allowed_api(std::string_view allow) {
  Response response = api_error_response(405, "method_not_allowed", "Method not allowed.");
  append_response_header(response, "Allow", std::string(allow));
  return response;
}

Response unauthorized_api() {
  return api_error_response(401, "unauthenticated", "Authentication required.");
}

Response backend_api_error(const Error& error) {
  return api_error_response(status_for(error.code), code_for(error.code),
                            public_error_message(error));
}

std::string api_session_key(const SessionActor& actor) { return sse_session_key(actor); }

}  // namespace

Task<Response> route_api(RouterState& state, const Request& request) {
  auto auth_result = co_await api_actor(state, request);
  if (!auth_result.has_value()) {
    co_return backend_api_error(auth_result.error());
  }
  const ApiAuth& auth = *auth_result;
  if (!auth.actor.has_value()) {
    co_return unauthorized_api();
  }
  const SessionActor& actor = *auth.actor;
  const std::string locale = locale_of(request, &actor, state.config);
  const std::string locale_tag = locale_tag_of(request, &actor, state.config);
  state.content_language = locale;
  const std::string_view rest = std::string_view(request.path).substr(7);
  const std::vector<std::string> segments = path_segments(rest);
  if (segments.empty()) {
    co_return api_error_response(404, "not_found", "No such API route.");
  }

  if (segments[0] == "tasks") {
    if (segments.size() == 4 && segments[2] == "statement" && segments[3] == "preview") {
      if (!is_method(request, "POST")) {
        co_return method_not_allowed_api("POST");
      }
      if (request.body.size() > state.config.max_form_bytes) {
        co_return api_error_response(413, "payload_too_large",
                                     "The request exceeds the size limit.");
      }
      if (auto csrf = check_csrf(request, actor, state.config, auth.via_bearer);
          !csrf.has_value()) {
        co_return api_error_response(403, "permission_denied",
                                     public_error_message(csrf.error()));
      }
      std::string markdown_source;
      std::string explicit_locale_tag;
      const std::string_view body = request.body;
      const bool looks_json = !body.empty() && body.front() == '{';
      if (looks_json) {
        std::vector<std::pair<std::string, std::string>> fields;
        if (!parse_flat_json_strings(body, fields)) {
          co_return api_error_response(400, "invalid_json",
                                       "The request body is not a JSON object.");
        }
        for (const auto& [key, value] : fields) {
          if (key == "markdown_source") {
            markdown_source = value;
          } else if (key == "locale_tag") {
            explicit_locale_tag = value;
          }
        }
      } else {
        markdown_source = form_value(request, "markdown_source");
        explicit_locale_tag = form_value(request, "locale_tag");
      }
      if (markdown_source.empty()) {
        co_return api_error_response(400, "invalid_argument", "The statement source is empty.");
      }
      const std::string preview_tag =
          locale_tag_of(request, &actor, state.config, explicit_locale_tag);
      state.content_language = ui::catalog_locale(preview_tag).empty()
                                   ? locale
                                   : std::string(ui::catalog_locale(preview_tag));
      auto preview =
          co_await state.services.bank->preview_statement(actor, markdown_source, preview_tag);
      if (!preview.has_value()) {
        co_return backend_api_error(preview.error());
      }
      const auto trusted = html::TrustedHtml::from_sanitized(
          html::SanitizedSource::statement_html, preview->html);
      if (!trusted.has_value()) {
        co_return api_error_response(502, "invalid_statement",
                                     "The statement preview could not be rendered.");
      }
      const html::Html fragment = html::element(
          "div",
          {html::attr("class", "statement mt-6"),
           html::attr("lang", std::string(ui::catalog_locale(preview_tag)))},
          {html::Html(*trusted)});
      co_return html_response(200, fragment);
    }
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_api("GET");
    }
    if (segments.size() == 1) {
      TaskQuery query;
      query.locale = locale;
      query.locale_tag = locale_tag;
      query.search = query_value(request, "q");
      query.track = query_value(request, "track");
      query.cursor = query_value(request, "cursor");
      auto page = co_await state.services.bank->list_tasks(actor, query);
      if (!page.has_value()) {
        co_return backend_api_error(page.error());
      }
      co_return json_response(200, api::task_page_json(*page));
    }
    if (segments.size() == 2) {
      auto task = co_await state.services.bank->get_task(actor, segments[1], locale_tag);
      if (!task.has_value()) {
        co_return backend_api_error(task.error());
      }
      const auto trusted = html::TrustedHtml::from_sanitized(
          html::SanitizedSource::statement_html, task->statement_html);
      if (!trusted.has_value()) {
        co_return api_error_response(502, "invalid_statement",
                                     "The task statement could not be rendered.");
      }
      co_return json_response(200, api::task_detail_json(*task, trusted->fragment()));
    }
    co_return api_error_response(404, "not_found", "No such API route.");
  }

  if (segments[0] == "submissions") {
    if (segments.size() == 1) {
      if (!is_method(request, "POST")) {
        co_return method_not_allowed_api("POST");
      }
      if (request.body.size() > state.config.max_form_bytes) {
        co_return api_error_response(413, "payload_too_large",
                                     "The request exceeds the size limit.");
      }
      if (auto csrf = check_csrf(request, actor, state.config, auth.via_bearer);
          !csrf.has_value()) {
        co_return api_error_response(403, "permission_denied",
                                     public_error_message(csrf.error()));
      }
      std::string task_slug;
      std::string language;
      std::string source;
      std::string idempotency_key = header_value(request, "Idempotency-Key");
      const std::string_view body = request.body;
      const bool looks_json = !body.empty() && body.front() == '{';
      if (looks_json) {
        std::vector<std::pair<std::string, std::string>> fields;
        if (!parse_flat_json_strings(body, fields)) {
          co_return api_error_response(400, "invalid_json",
                                       "The request body is not a JSON object.");
        }
        for (const auto& [key, value] : fields) {
          if (key == "task_slug") {
            task_slug = value;
          } else if (key == "language") {
            language = value;
          } else if (key == "source") {
            source = value;
          } else if (key == "idempotency_key") {
            idempotency_key = value;
          }
        }
      } else {
        task_slug = form_value(request, "task_slug");
        language = form_value(request, "language");
        source = form_value(request, "source");
        if (idempotency_key.empty()) {
          idempotency_key = form_value(request, "idempotency_key");
        }
      }
      if (source.size() > state.config.max_source_bytes) {
        co_return api_error_response(413, "payload_too_large",
                                     "The source exceeds the 1 MiB limit.");
      }
      auto accepted = co_await state.services.submission->create_submission(
          actor, task_slug, language, source, idempotency_key);
      if (!accepted.has_value()) {
        co_return backend_api_error(accepted.error());
      }
      co_return json_response(
          201, api::submission_accepted_json(*accepted),
          {Header{"Location", "/api/v1/submissions/" + url_encode(accepted->submission_id)}});
    }
    if (segments.size() == 2 && is_method(request, "GET")) {
      auto status = co_await state.services.submission->get_submission(actor, segments[1]);
      if (!status.has_value()) {
        co_return backend_api_error(status.error());
      }
      co_return json_response(200, api::submission_status_json(*status));
    }
    if (segments.size() == 2 && !is_method(request, "GET")) {
      co_return method_not_allowed_api("GET");
    }
    if (segments.size() == 3 && segments[2] == "stream") {
      if (!is_method(request, "GET")) {
        co_return method_not_allowed_api("GET");
      }
      auto status = co_await state.services.submission->get_submission(actor, segments[1]);
      if (!status.has_value()) {
        co_return backend_api_error(status.error());
      }
      co_return sse_response(status->stream_topic, api_session_key(actor), actor, segments[1],
                             parse_stream_cursor(request, status->run_id), &*status);
    }
    co_return api_error_response(404, "not_found", "No such API route.");
  }

  if (segments[0] == "classrooms" && segments.size() == 3) {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_api("GET");
    }
    const std::string& classroom_id = segments[1];
    const std::string& tab = segments[2];
    if (tab == "assignments") {
      auto rows = co_await state.services.classroom->get_assignments(actor, classroom_id);
      if (!rows.has_value()) {
        co_return backend_api_error(rows.error());
      }
      co_return json_response(200, api::assignments_json(*rows));
    }
    if (tab == "people") {
      auto rows = co_await state.services.classroom->get_people(actor, classroom_id);
      if (!rows.has_value()) {
        co_return backend_api_error(rows.error());
      }
      co_return json_response(200, api::people_json(*rows));
    }
    if (tab == "grades") {
      auto rows = co_await state.services.classroom->get_grades(actor, classroom_id);
      if (!rows.has_value()) {
        co_return backend_api_error(rows.error());
      }
      co_return json_response(200, api::grades_json(*rows));
    }
    if (tab == "similarity") {
      auto rows = co_await state.services.classroom->get_similarity(actor, classroom_id);
      if (!rows.has_value()) {
        co_return backend_api_error(rows.error());
      }
      co_return json_response(200, api::similarity_json(*rows));
    }
    co_return api_error_response(404, "not_found", "No such API route.");
  }

  if (segments[0] == "admin" && segments.size() == 2 && segments[1] == "overview") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_api("GET");
    }
    if (actor.kind != ActorKind::admin) {
      co_return api_error_response(403, "permission_denied",
                                   "Administrator access is required.");
    }
    if (auth.via_bearer || !actor.has_step_up) {
      co_return api_error_response(
          403, "step_up_required",
          "Administrative API access requires an interactive step-up session.");
    }
    auto overview = co_await state.services.admin->overview(actor);
    if (!overview.has_value()) {
      co_return backend_api_error(overview.error());
    }
    co_return json_response(200, api::admin_overview_json(*overview));
  }

  co_return api_error_response(404, "not_found", "No such API route.");
}

}  // namespace cms::gateway::detail
