#include "pages_common.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway::pages {
namespace {

using detail::heading;
using detail::shell_options;
using detail::state_label;
using html::attr;
using html::element;
using html::void_element;
using ui::AlertTone;
using ui::Html;

Html page_with_shell(const SessionActor& actor, std::string_view locale, std::string_view title,
                     std::string_view active_nav, const Html& body,
                     std::vector<std::string> scripts = {}, std::string_view raw_query = "") {
  return ui::page_shell(
      shell_options(actor, locale, title, active_nav, std::move(scripts), raw_query), body);
}

std::vector<std::string> normalized_languages(const std::vector<std::string>& languages) {
  if (!languages.empty()) {
    return languages;
  }
  return {"cpp", "python", "java", "rust"};
}

std::string selected_language(const std::vector<std::string>& languages,
                              std::string_view requested) {
  for (const std::string& language : languages) {
    if (language == requested) {
      return language;
    }
  }
  return languages.front();
}

Html examples_section(const std::vector<ExampleCase>& examples) {
  if (examples.empty()) {
    return Html();
  }
  std::vector<Html> blocks{detail::section_heading("Examples")};
  for (const ExampleCase& example : examples) {
    std::vector<Html> children{
        element("h3", {attr("class", "mt-4 text-base")}, {Html("Example")}),
        element("p", {attr("class", "text-sm")}, {Html("Input")}),
        ui::preformatted(example.input),
        element("p", {attr("class", "mt-2 text-sm")}, {Html("Output")}),
        ui::preformatted(example.output),
    };
    blocks.push_back(element("div", {}, children));
  }
  return element("section", {}, blocks);
}

std::string task_next_href(const TaskQuery& query, const TaskPage& page,
                           std::string_view locale) {
  std::string target = "/tasks?cursor=" + url_encode(page.next_cursor);
  if (!query.search.empty()) {
    target += "&q=" + url_encode(query.search);
  }
  if (!query.track.empty()) {
    target += "&track=" + url_encode(query.track);
  }
  return ui::localized_href(target, locale);
}

}  // namespace

Html task_bank(const SessionActor& actor, std::string_view locale, const TaskPage& page,
               const TaskQuery& query, std::string_view raw_query) {
  ui::InputModel search;
  search.id = "q";
  search.name = "q";
  search.label = "Search tasks";
  search.type = "search";
  search.value = query.search;
  std::vector<Html> form_children{ui::form_input(search), ui::button("Search", "submit", "ghost")};
  if (!query.track.empty()) {
    form_children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "track"),
                                                   attr("value", query.track)}));
  }
  if (locale == "th") {
    form_children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "lang"),
                                                   attr("value", "th")}));
  }
  Html search_form = element(
      "form",
      {attr("method", "get"), attr("action", ui::localized_href("/tasks", locale)),
       attr("class", "mt-4")},
      form_children);
  Html body = heading("Task bank");
  body += search_form;
  if (page.items.empty()) {
    std::string message = "No tasks are available yet.";
    if (!query.search.empty() || !query.track.empty()) {
      message = "No task matches";
      if (!query.search.empty()) {
        message += " the search \"" + query.search + "\"";
      }
      if (!query.track.empty()) {
        message += (query.search.empty() ? " the track \"" : " in the track \"") + query.track +
                   "\"";
      }
      message.push_back('.');
    }
    body += element("div", {attr("class", "mt-6")},
                    {ui::empty_state("No tasks found", message)});
  } else {
    std::vector<Html> cards;
    for (const TaskSummary& task : page.items) {
      cards.push_back(ui::task_card(task, locale));
    }
    body += element("div", {attr("class", "mt-6 grid gap-4")}, cards);
  }
  if (!page.next_cursor.empty()) {
    body += element("p", {attr("class", "mt-4")},
                    {ui::link(task_next_href(query, page, locale), "Next page")});
  }
  return page_with_shell(actor, locale, "Task bank", "tasks", body, {}, raw_query);
}

Html problem_solver(const SessionActor& actor, std::string_view locale, const TaskDetail& task,
                    std::string_view language, std::string_view error,
                    std::string_view content_language,
                    std::string_view raw_query) {
  static_cast<void>(locale);
  const std::string content_lang = ui::normalized_content_language(content_language);
  const std::string& page_locale = content_lang;
  Html body = heading(task.title, content_lang);
  std::string meta = "Time limit " + std::to_string(task.time_limit_ms) + " ms";
  meta += " · Memory limit " + std::to_string(task.memory_limit_kb / 1024) + " MB";
  meta += " · Rating " + std::to_string(task.rating);
  if (!task.difficulty.empty()) {
    meta += " · Difficulty " + ui::difficulty_label(task.difficulty);
  }
  body += ui::paragraph(meta);
  const auto statement =
      html::TrustedHtml::from_sanitized(html::SanitizedSource::statement_html, task.statement_html);
  if (statement.has_value()) {
    body += ui::statement_block(*statement, content_lang);
  } else {
    body += ui::alert(AlertTone::error,
                      "The task statement could not be rendered safely and was withheld.");
  }
  body += examples_section(task.examples);
  const std::vector<std::string> languages = normalized_languages(task.languages);
  ui::SubmissionFormModel form;
  form.task_slug = task.slug;
  form.csrf_token = actor.csrf_token;
  form.starter_source = task.starter_source;
  form.language = selected_language(languages, language);
  form.languages = languages;
  form.error = std::string(error);
  form.locale = page_locale;
  body += ui::submission_form(form);
  body += ui::verdict_panel("", {});
  return page_with_shell(actor, page_locale, task.title, "tasks", body,
                         {"/static/island.js", "/static/verdict.js", "/static/forms.js"},
                         raw_query);
}

Html submission_status(const SessionActor& actor, std::string_view locale,
                       const SubmissionStatus& status, std::string_view raw_query) {
  Html body = heading("Submission");
  body += ui::paragraph("Status: " + state_label(status.state));
  if (status.state == "finished" && status.max_score > 0) {
    body += ui::paragraph("Verdict: " + ui::verdict_label(status.verdict) + ". Score: " +
                          std::to_string(status.score) + " / " +
                          std::to_string(status.max_score) + ".");
  } else {
    body += ui::paragraph("The judge has not returned a score yet.");
  }
  body += element("p", {attr("class", "mt-4")},
                  {ui::link(ui::localized_href("/tasks", locale), "Back to the task bank")});
  body += ui::verdict_panel("/submissions/" + url_encode(status.submission_id) + "/stream",
                            status.tests);
  return page_with_shell(actor, locale, "Submission", "tasks", body, {"/static/verdict.js"},
                         raw_query);
}

Html error_page(int status, std::string_view locale, std::string_view title,
                std::string_view message, const SessionActor& actor,
                std::string_view raw_query) {
  Html body = heading(title);
  body += ui::paragraph("Error " + std::to_string(status));
  body += ui::paragraph(message);
  const std::string destination =
      actor.principal_id.empty() ? "/auth/sign-in" : "/tasks";
  const std::string label =
      actor.principal_id.empty() ? "Return to sign in" : "Return to the task bank";
  body += element("p", {attr("class", "mt-6")},
                  {ui::link(ui::localized_href(destination, locale), label)});
  return page_with_shell(actor, locale, title, "", body, {}, raw_query);
}

}  // namespace cms::gateway::pages
