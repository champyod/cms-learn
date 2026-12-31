#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/pages.hpp>

#include "routes_internal.hpp"

namespace cms::gateway::detail {
namespace {

Response method_not_allowed_pages(std::string_view locale, std::string_view allow,
                                  const SessionActor* actor = nullptr) {
  Response response =
      error_page_response(405, locale, "Method not allowed",
                          "This address accepts " + std::string(allow) + " requests.", actor);
  append_response_header(response, "Allow", std::string(allow));
  return response;
}

bool is_method(const Request& request, std::string_view method) {
  return request.method == method;
}

Response submission_error_response(const Request& request, int status, std::string_view locale,
                                   std::string_view title, std::string_view message,
                                   const SessionActor& actor) {
  if (header_value(request, "HX-Request") == "true") {
    ui::Html panel = html::element(
        "section",
        {html::attr("id", "verdict-panel"), html::attr("class", "mt-6"),
         html::attr("role", "alert"), html::attr("aria-live", "assertive")},
        {ui::alert(ui::AlertTone::error, message)});
    return html_response(status, panel);
  }
  return error_page_response(status, locale, title, message, &actor, request.query_string);
}

std::string sign_in_next_target(const Request& request, std::string_view locale) {
  std::string query;
  for (const auto& [name, value] : parse_pairs(request.query_string)) {
    if (name != "q" && name != "track" && name != "cursor" && name != "lang") {
      continue;
    }
    if (!query.empty()) {
      query.push_back('&');
    }
    query += url_encode(name);
    query.push_back('=');
    query += url_encode(value);
  }
  if (locale == "th" && query.find("lang=") == std::string::npos) {
    if (!query.empty()) {
      query.push_back('&');
    }
    query += "lang=th";
  }
  std::string target = request.path;
  if (!query.empty()) {
    target.push_back('?');
    target += query;
  }
  return target;
}

}  // namespace

Task<Response> route_pages(RouterState& state, const Request& request) {
  const std::string initial_locale = locale_of(request, nullptr, state.config);
  state.content_language = initial_locale;
  auto actor_result = co_await cookie_actor(state, request);
  if (!actor_result.has_value()) {
    co_return error_from_backend(actor_result.error(), initial_locale, nullptr);
  }
  if (!actor_result->has_value()) {
    if (!is_method(request, "GET")) {
      co_return error_page_response(401, initial_locale, "Sign-in required",
                                    "Sign in before performing this action.");
    }
    co_return redirect_response(
        "/auth/sign-in?next=" + url_encode(sign_in_next_target(request, initial_locale)));
  }
  const SessionActor actor = **actor_result;
  const std::string locale = locale_of(request, &actor, state.config);
  const std::string locale_tag = locale_tag_of(request, &actor, state.config);
  state.content_language = locale;
  const std::string& raw_query = request.query_string;
  const std::vector<std::string> segments = path_segments(request.path);

  if (segments.empty()) {
    co_return redirect_response(ui::localized_href("/tasks", locale));
  }

  if (segments[0] == "tasks") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_pages(locale, "GET", &actor);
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
        co_return error_from_backend(page.error(), locale, &actor);
      }
      co_return html_response(200, pages::task_bank(actor, locale, *page, query, raw_query));
    }
    if (segments.size() == 2) {
      auto task = co_await state.services.bank->get_task(actor, segments[1], locale_tag);
      if (!task.has_value()) {
        co_return error_from_backend(task.error(), locale, &actor);
      }
      const std::string content_language = ui::normalized_content_language(task->locale);
      state.content_language = content_language;
      co_return html_response(200, pages::problem_solver(actor, locale, *task,
                                                         query_value(request, "language"), "",
                                                         content_language, raw_query));
    }
    co_return error_page_response(404, locale, "Not found", "No such task route.", &actor,
                                  raw_query);
  }

  if (segments[0] == "submissions") {
    if (segments.size() == 1) {
      if (!is_method(request, "POST")) {
        co_return method_not_allowed_pages(locale, "POST", &actor);
      }
      if (request.body.size() > state.config.max_form_bytes) {
        co_return submission_error_response(request, 413, locale, "Payload too large",
                                            "The submission exceeds the request size limit.",
                                            actor);
      }
      if (auto csrf = check_csrf(request, actor, state.config, false); !csrf.has_value()) {
        co_return submission_error_response(request, 403, locale, "Access denied",
                                            public_error_message(csrf.error()), actor);
      }
      const std::string source = form_value(request, "source");
      if (source.size() > state.config.max_source_bytes) {
        co_return submission_error_response(request, 413, locale, "Payload too large",
                                            "The source exceeds the 1 MiB limit.", actor);
      }
      if (source.empty()) {
        co_return submission_error_response(request, 400, locale, "Bad request",
                                            "Source code is required.", actor);
      }
      std::string idempotency_key = header_value(request, "Idempotency-Key");
      if (idempotency_key.empty()) {
        idempotency_key = form_value(request, "idempotency_key");
      }
      auto accepted = co_await state.services.submission->create_submission(
          actor, form_value(request, "task_slug"), form_value(request, "language"), source,
          idempotency_key);
      if (!accepted.has_value()) {
        if (header_value(request, "HX-Request") == "true") {
          co_return submission_error_response(request, status_for(accepted.error().code), locale,
                                              "Request failed",
                                              public_error_message(accepted.error()), actor);
        }
        co_return error_from_backend(accepted.error(), locale, &actor);
      }
      const std::string encoded_id = url_encode(accepted->submission_id);
      const std::string location =
          ui::localized_href("/submissions/" + encoded_id, locale);
      if (header_value(request, "HX-Request") == "true") {
        co_return html_response(201, ui::verdict_panel("/submissions/" + encoded_id + "/stream", {}),
                                {Header{"Location", location}});
      }
      co_return redirect_response(location);
    }
    if (segments.size() == 2 && is_method(request, "GET")) {
      auto status = co_await state.services.submission->get_submission(actor, segments[1]);
      if (!status.has_value()) {
        co_return error_from_backend(status.error(), locale, &actor);
      }
      co_return html_response(200, pages::submission_status(actor, locale, *status, raw_query));
    }
    if (segments.size() == 3 && segments[2] == "stream" && is_method(request, "GET")) {
      auto status = co_await state.services.submission->get_submission(actor, segments[1]);
      if (!status.has_value()) {
        co_return error_from_backend(status.error(), locale, &actor);
      }
      co_return sse_response(status->stream_topic, sse_session_key(actor), actor, segments[1],
                             parse_stream_cursor(request, status->run_id), &*status);
    }
    if ((segments.size() == 2 || segments.size() == 3) && !is_method(request, "GET")) {
      co_return method_not_allowed_pages(locale, "GET", &actor);
    }
    co_return error_page_response(404, locale, "Not found", "No such submission route.", &actor,
                                  raw_query);
  }

  if (segments[0] == "classrooms" && segments.size() == 1) {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_pages(locale, "GET", &actor);
    }
    auto classrooms = co_await state.services.classroom->list_classrooms(actor);
    if (!classrooms.has_value()) {
      co_return error_from_backend(classrooms.error(), locale, &actor);
    }
    state.content_language = "en";
    co_return html_response(200,
                            pages::classroom_index(actor, locale, *classrooms, raw_query));
  }

  if (segments[0] == "classrooms" && segments.size() == 3) {
    const std::string& classroom_id = segments[1];
    const std::string& tab = segments[2];
    if (tab == "announcements") {
      if (!is_method(request, "POST")) {
        co_return method_not_allowed_pages(locale, "POST", &actor);
      }
      if (request.body.size() > state.config.max_form_bytes) {
        co_return error_page_response(413, locale, "Payload too large",
                                      "The announcement exceeds the request size limit.", &actor,
                                      raw_query);
      }
      if (auto csrf = check_csrf(request, actor, state.config, false); !csrf.has_value()) {
        co_return error_page_response(403, locale, "Access denied",
                                      public_error_message(csrf.error()), &actor, raw_query);
      }
      const std::string title = form_value(request, "title");
      const std::string body = form_value(request, "body");
      const std::string idempotency_key = header_value(request, "Idempotency-Key");
      auto posted = co_await state.services.classroom->post_announcement(
          actor, classroom_id, title, body, idempotency_key);
      if (!posted.has_value()) {
        if (posted.error().code == ErrorCode::invalid_argument) {
          auto stream = co_await state.services.classroom->get_stream(actor, classroom_id);
          if (!stream.has_value()) {
            co_return error_from_backend(stream.error(), locale, &actor);
          }
          state.content_language = ui::normalized_content_language(stream->language);
          co_return html_response(
              400, pages::classroom_stream(
                       actor, locale, *stream,
                       "The announcement could not be posted. Check the title and body, then try "
                       "again.",
                       title, body, raw_query));
        }
        co_return error_from_backend(posted.error(), locale, &actor);
      }
      co_return redirect_response(
          ui::localized_href("/classrooms/" + url_encode(classroom_id) + "/stream", locale));
    }
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_pages(locale, "GET", &actor);
    }
    auto stream = co_await state.services.classroom->get_stream(actor, classroom_id);
    if (!stream.has_value()) {
      co_return error_from_backend(stream.error(), locale, &actor);
    }
    const std::string content_language = ui::normalized_content_language(stream->language);
    state.content_language = content_language;
    if (tab == "stream") {
      co_return html_response(200,
                              pages::classroom_stream(actor, locale, *stream, "", "", "",
                                                      raw_query));
    }
    if (tab == "assignments") {
      auto rows = co_await state.services.classroom->get_assignments(actor, classroom_id);
      if (!rows.has_value()) {
        co_return error_from_backend(rows.error(), locale, &actor);
      }
      co_return html_response(200, pages::classroom_assignments(actor, locale, stream->id,
                                                                stream->name, *rows, content_language,
                                                                raw_query));
    }
    if (tab == "people") {
      auto rows = co_await state.services.classroom->get_people(actor, classroom_id);
      if (!rows.has_value()) {
        co_return error_from_backend(rows.error(), locale, &actor);
      }
      co_return html_response(200, pages::classroom_people(actor, locale, stream->id,
                                                           stream->name, *rows, content_language,
                                                           raw_query));
    }
    if (tab == "grades") {
      auto rows = co_await state.services.classroom->get_grades(actor, classroom_id);
      if (!rows.has_value()) {
        co_return error_from_backend(rows.error(), locale, &actor);
      }
      co_return html_response(200, pages::classroom_grades(actor, locale, stream->id,
                                                           stream->name, *rows, content_language,
                                                           raw_query));
    }
    if (tab == "similarity") {
      auto rows = co_await state.services.classroom->get_similarity(actor, classroom_id);
      if (!rows.has_value()) {
        co_return error_from_backend(rows.error(), locale, &actor);
      }
      co_return html_response(200, pages::classroom_similarity(actor, locale, stream->id,
                                                               stream->name, *rows, content_language,
                                                               raw_query));
    }
    co_return error_page_response(404, locale, "Not found", "No such classroom page.", &actor,
                                  raw_query);
  }

  if (segments[0] == "admin") {
    if (!is_method(request, "GET")) {
      co_return method_not_allowed_pages(locale, "GET", &actor);
    }
    if (actor.kind != ActorKind::admin) {
      co_return error_page_response(403, locale, "Access denied",
                                    "Administrator access is required.", &actor, raw_query);
    }
    if (!actor.has_step_up) {
      std::string next_target = request.path;
      if (locale == "th") {
        next_target += "?lang=th";
      }
      std::string location = "/auth/step-up?next=" + url_encode(next_target);
      if (locale == "th") {
        location += "&lang=th";
      }
      co_return redirect_response(location);
    }
    if (segments.size() == 1) {
      auto overview = co_await state.services.admin->overview(actor);
      if (!overview.has_value()) {
        co_return error_from_backend(overview.error(), locale, &actor);
      }
      co_return html_response(200, pages::admin_overview(actor, locale, *overview, raw_query));
    }
    if (segments.size() == 2 && segments[1] == "accounts") {
      auto accounts = co_await state.services.admin->accounts(actor);
      if (!accounts.has_value()) {
        co_return error_from_backend(accounts.error(), locale, &actor);
      }
      co_return html_response(200, pages::admin_accounts(actor, locale, *accounts, raw_query));
    }
    if (segments.size() == 2 && segments[1] == "settings") {
      auto settings = co_await state.services.admin->settings(actor);
      if (!settings.has_value()) {
        co_return error_from_backend(settings.error(), locale, &actor);
      }
      co_return html_response(200, pages::admin_settings(actor, locale, *settings, raw_query));
    }
    if (segments.size() == 2 && segments[1] == "audit") {
      auto rows = co_await state.services.admin->audit(actor, 50);
      if (!rows.has_value()) {
        co_return error_from_backend(rows.error(), locale, &actor);
      }
      co_return html_response(200, pages::admin_audit(actor, locale, *rows, raw_query));
    }
    co_return error_page_response(404, locale, "Not found", "No such admin page.", &actor,
                                  raw_query);
  }

  co_return error_page_response(404, locale, "Not found", "No such page.", &actor, raw_query);
}

}  // namespace cms::gateway::detail
