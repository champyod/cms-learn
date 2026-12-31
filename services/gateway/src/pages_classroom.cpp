#include "pages_common.hpp"

#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cms::gateway::pages {
namespace {

using detail::format_timestamp;
using detail::heading;
using detail::shell_options;
using html::attr;
using html::element;
using html::void_element;
using ui::AlertTone;
using ui::Html;

Html page_with_shell(const SessionActor& actor, std::string_view locale, std::string_view title,
                     const Html& body, std::vector<std::string> scripts = {},
                     std::string_view raw_query = "") {
  return ui::page_shell(
      shell_options(actor, locale, title, "classrooms", std::move(scripts), raw_query), body);
}

Html classroom_header(std::string_view classroom_id, std::string_view classroom_name,
                      std::string_view active, std::string_view locale,
                      std::string_view content_lang) {
  Html header = heading(classroom_name, content_lang);
  header += ui::classroom_tabs(classroom_id, active, locale);
  return header;
}

std::string role_label(std::string_view role) {
  if (role == "teacher") {
    return "Teacher";
  }
  if (role == "admin") {
    return "Administrator";
  }
  if (role == "learner") {
    return "Learner";
  }
  return "Member";
}

std::string method_label(std::string_view method) {
  if (method == "winnowing") {
    return "Winnowing fingerprints";
  }
  if (method == "tokens") {
    return "Token overlap";
  }
  return "Similarity check";
}

Html announcement_body(const Announcement& announcement, std::string_view role) {
  const auto trusted = html::TrustedHtml::from_sanitized(
      html::SanitizedSource::announcement_html, announcement.body_html);
  if (!trusted.has_value()) {
    if (role == "teacher" || role == "admin") {
      return ui::alert(
          AlertTone::warning,
          "Announcement \"" + announcement.title +
              "\" could not be rendered safely. Ask the author to repost it; the current body is "
              "withheld from learners.");
    }
    return ui::alert(AlertTone::warning, "This announcement is temporarily unavailable.");
  }
  const std::string language = ui::normalized_content_language(announcement.language);
  return element("div", {attr("class", "statement mt-2"), attr("lang", language)},
                 {Html(*trusted)});
}

Html announcement_form(const SessionActor& actor, std::string_view classroom_id,
                       std::string_view locale, std::string_view draft_title,
                       std::string_view draft_body, std::string_view error) {
  ui::InputModel title;
  title.id = "announcement-title";
  title.name = "title";
  title.label = "Announcement title";
  title.value = std::string(draft_title);
  title.is_required = true;

  ui::TextareaModel body;
  body.id = "announcement-body";
  body.name = "body";
  body.label = "Announcement body";
  body.value = std::string(draft_body);
  body.rows = 5;
  body.help =
      "Plain text or simple HTML (paragraphs, lists, links). Unsafe HTML is rejected.";

  std::vector<Html> children;
  if (!error.empty()) {
    children.push_back(ui::alert(AlertTone::error, error));
  }
  children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "csrf_token"),
                                           attr("value", actor.csrf_token)}));
  children.push_back(ui::form_input(title));
  children.push_back(ui::textarea_field(body));
  children.push_back(ui::button("Post announcement"));
  return element(
      "form",
      {attr("method", "post"),
       attr("action", ui::localized_href(
                          "/classrooms/" + url_encode(classroom_id) + "/announcements", locale)),
       attr("class", "mt-6"), attr("data-confirm", "Post this announcement to the whole class?")},
      children);
}

}  // namespace

Html classroom_index(const SessionActor& actor, std::string_view locale,
                     const std::vector<ClassroomSummary>& classrooms,
                     std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.classrooms);
  if (classrooms.empty()) {
    body += element("div", {attr("class", "mt-6")},
                    {ui::empty_state("No classrooms yet", "Join a classroom to see lessons here.")});
  } else {
    std::vector<Html> cards;
    for (const ClassroomSummary& classroom : classrooms) {
      const std::string href =
          ui::localized_href("/classrooms/" + url_encode(classroom.id) + "/stream", locale);
      Html card_body;
      card_body += ui::paragraph("Your role: " + role_label(classroom.role));
      card_body += element("p", {attr("class", "mt-2")}, {ui::link(href, "Open classroom")});
      cards.push_back(
          ui::card(classroom.name, card_body, ui::normalized_content_language(classroom.language)));
    }
    body += element("div", {attr("class", "mt-6 grid gap-4")}, cards);
  }
  return page_with_shell(actor, locale, text.classrooms, body, {}, raw_query);
}

Html classroom_stream(const SessionActor& actor, std::string_view locale,
                      const ClassroomStream& stream, std::string_view error,
                      std::string_view draft_title, std::string_view draft_body,
                      std::string_view raw_query) {
  const std::string content_lang = ui::normalized_content_language(stream.language);
  Html body = classroom_header(stream.id, stream.name, "stream", locale, content_lang);
  body += element("p", {attr("lang", content_lang)}, {Html(stream.description)});
  const bool is_teacher = stream.role == "teacher" || stream.role == "admin";
  std::vector<std::string> scripts;
  if (is_teacher) {
    body += announcement_form(actor, stream.id, locale, draft_title, draft_body, error);
    scripts.push_back("/static/forms.js");
  }
  if (stream.announcements.empty()) {
    body += element("div", {attr("class", "mt-6")},
                    {ui::empty_state("No announcements yet", "Posts from teachers appear here.")});
  } else {
    std::vector<Html> cards;
    for (const Announcement& announcement : stream.announcements) {
      const std::string announcement_lang =
          ui::normalized_content_language(announcement.language);
      std::vector<Html> children{
          element("h2", {attr("class", "text-base"), attr("lang", announcement_lang)},
                  {Html(announcement.title)}),
          element("p", {attr("class", "text-xs")},
                  {Html(announcement.author + " · " +
                        format_timestamp(announcement.created_at, locale))}),
          announcement_body(announcement, stream.role),
      };
      cards.push_back(
          element("article", {attr("class", "card rounded border border-base-300 p-4")}, children));
    }
    body += element("div", {attr("class", "mt-6 grid gap-4")}, cards);
  }
  return page_with_shell(actor, locale, stream.name, body, scripts, raw_query);
}

Html classroom_assignments(const SessionActor& actor, std::string_view locale,
                           std::string_view classroom_id, std::string_view classroom_name,
                           const std::vector<Assignment>& assignments,
                           std::string_view content_language,
                           std::string_view raw_query) {
  Html body = classroom_header(classroom_id, classroom_name, "assignments", locale,
                               ui::normalized_content_language(content_language));
  if (assignments.empty()) {
    body += ui::empty_state("Assignments", "No assignments have been posted.");
    return page_with_shell(actor, locale, classroom_name, body, {}, raw_query);
  }
  std::vector<Html> header_cells;
  for (const std::string_view header :
       {"Assignment", "Task", "Due", "Submitted", "Score"}) {
    header_cells.push_back(element("th", {attr("scope", "col")}, {Html(header)}));
  }
  const auto& text = ui::strings(locale);
  std::vector<Html> rows;
  for (const Assignment& assignment : assignments) {
    const std::string score =
        assignment.is_submitted && assignment.max_score > 0
            ? std::to_string(assignment.score) + " / " + std::to_string(assignment.max_score)
            : "Not graded";
    Html task_link = ui::link(
        ui::localized_href("/tasks/" + url_encode(assignment.task_slug), locale), text.open_task);
    rows.push_back(element(
        "tr", {},
        {element("td", {}, {Html(assignment.title)}), element("td", {}, {task_link}),
         element("td", {}, {Html(format_timestamp(assignment.due_at, locale))}),
         element("td", {}, {Html(assignment.is_submitted ? "Yes" : "No")}),
         element("td", {}, {Html(score)})}));
  }
  body += element(
      "div", {attr("class", "table-wrap")},
      {element(
          "table", {attr("class", "table w-full")},
          {element("caption", {attr("class", "text-left text-sm")}, {Html("Assignments")}),
           element("thead", {}, {element("tr", {}, header_cells)}),
           element("tbody", {}, rows)})});
  return page_with_shell(actor, locale, classroom_name, body, {}, raw_query);
}

Html classroom_people(const SessionActor& actor, std::string_view locale,
                      std::string_view classroom_id, std::string_view classroom_name,
                      const std::vector<Person>& people, std::string_view content_language,
                      std::string_view raw_query) {
  Html body = classroom_header(classroom_id, classroom_name, "people", locale,
                               ui::normalized_content_language(content_language));
  ui::TableModel table;
  table.caption = "People";
  table.headers = {"Name", "Role", "External"};
  table.empty_message = "No people are enrolled yet.";
  for (const Person& person : people) {
    table.rows.push_back({person.display_name, role_label(person.role),
                          person.is_external ? "Yes" : "No"});
  }
  body += ui::table(table);
  return page_with_shell(actor, locale, classroom_name, body, {}, raw_query);
}

Html classroom_grades(const SessionActor& actor, std::string_view locale,
                      std::string_view classroom_id, std::string_view classroom_name,
                      const std::vector<GradeRow>& grades, std::string_view content_language,
                      std::string_view raw_query) {
  Html body = classroom_header(classroom_id, classroom_name, "grades", locale,
                               ui::normalized_content_language(content_language));
  ui::TableModel table;
  table.caption = "Grades";
  table.headers = {"Student", "Assignment", "Score", "Max", "Percent"};
  table.empty_message = "No grades have been recorded yet.";
  for (const GradeRow& grade : grades) {
    if (grade.max_score <= 0) {
      table.rows.push_back({grade.student, grade.assignment, "-", "-", "Not graded"});
    } else {
      table.rows.push_back({grade.student, grade.assignment, std::to_string(grade.score),
                            std::to_string(grade.max_score),
                            std::to_string(grade.percent) + "%"});
    }
  }
  body += ui::table(table);
  return page_with_shell(actor, locale, classroom_name, body, {}, raw_query);
}

Html classroom_similarity(const SessionActor& actor, std::string_view locale,
                          std::string_view classroom_id, std::string_view classroom_name,
                          const std::vector<SimilarityPair>& pairs,
                          std::string_view content_language,
                          std::string_view raw_query) {
  Html body = classroom_header(classroom_id, classroom_name, "similarity", locale,
                               ui::normalized_content_language(content_language));
  ui::TableModel table;
  table.caption = "Similarity";
  table.headers = {"Left submission", "Right submission", "Score", "Method"};
  table.empty_message = "No similarity pairs have been recorded.";
  for (std::size_t index = 0; index < pairs.size(); ++index) {
    const SimilarityPair& pair = pairs[index];
    const long percent = std::lround(pair.score * 100.0);
    table.rows.push_back({"Submission " + std::to_string(index + 1) + " (left)",
                          "Submission " + std::to_string(index + 1) + " (right)",
                          std::to_string(percent) + "%", method_label(pair.method)});
  }
  body += ui::table(table);
  return page_with_shell(actor, locale, classroom_name, body, {}, raw_query);
}

}  // namespace cms::gateway::pages
