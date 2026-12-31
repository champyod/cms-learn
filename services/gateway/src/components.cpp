#include <cms/gateway/components.hpp>

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/messages.hpp>
#include <cms/gateway/url.hpp>

namespace cms::gateway::ui {
namespace {

using html::attr;
using html::boolean_attr;
using html::element;
using html::void_element;

Html text_node(std::string_view text) { return Html(text); }

std::string tone_class(std::string_view tone) {
  if (tone == "ok" || tone == "success") {
    return "badge-success";
  }
  if (tone == "warn" || tone == "warning") {
    return "badge-warning";
  }
  if (tone == "bad" || tone == "error") {
    return "badge-error";
  }
  return "badge-neutral";
}

Html script_tag(const std::string& source) {
  if (source.empty() || source.front() != '/') {
    throw std::invalid_argument("script source must be a same-origin path");
  }
  return html::script_ref(source);
}

Html head_section(const PageShellOptions& options) {
  std::vector<Html> heads{
      void_element("meta", {attr("charset", "utf-8")}),
      void_element("meta", {attr("name", "viewport"),
                            attr("content", "width=device-width, initial-scale=1")}),
      void_element("meta", {attr("name", "color-scheme"), attr("content", "dark")}),
      element("title", {}, {text_node(options.title)}),
      void_element("link", {attr("rel", "icon"), attr("href", "/static/favicon.svg"),
                            attr("type", "image/svg+xml")}),
      void_element("link", {attr("rel", "stylesheet"), attr("href", "/static/app.css")}),
      void_element("link", {attr("rel", "stylesheet"), attr("href", "/static/gateway.css")}),
      html::script_ref("/static/htmx.min.js"),
  };
  if (!options.description.empty()) {
    heads.push_back(void_element(
        "meta", {attr("name", "description"), attr("content", options.description)}));
  }
  if (!options.csrf_token.empty()) {
    heads.push_back(void_element(
        "meta", {attr("name", "csrf-token"), attr("content", options.csrf_token)}));
  }
  for (const std::string& script : options.scripts) {
    heads.push_back(script_tag(script));
  }
  return element("head", {}, heads);
}

Html field_error(const std::string& id, const std::string& error) {
  if (error.empty()) {
    return Html();
  }
  return element("p", {attr("id", id + "-error"), attr("class", "text-sm text-error"),
                       attr("role", "alert")},
                 {text_node(error)});
}

std::string described_by(const std::string& id, const std::string& help, const std::string& error) {
  std::string ids;
  if (!help.empty()) {
    ids += id + "-help";
  }
  if (!error.empty()) {
    if (!ids.empty()) {
      ids.push_back(' ');
    }
    ids += id + "-error";
  }
  return ids;
}

}  // namespace

std::string localized_href(std::string_view path, std::string_view locale) {
  if (locale != "th") {
    return std::string(path);
  }
  const std::string separator = path.find('?') == std::string_view::npos ? "?" : "&";
  return std::string(path) + separator + "lang=th";
}

std::string language_switch_href(std::string_view query, std::string_view other_locale) {
  std::string kept;
  std::size_t start = 0;
  while (start <= query.size()) {
    const std::size_t end = query.find('&', start);
    const std::string_view part =
        end == std::string_view::npos ? query.substr(start) : query.substr(start, end - start);
    bool safe = !part.empty() && part.rfind("lang=", 0) != 0;
    for (const char character : part) {
      const bool allowed = (character >= 'a' && character <= 'z') ||
                           (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') || character == '%' ||
                           character == '=' || character == '+' || character == '-' ||
                           character == '_' || character == '.' || character == '~';
      if (!allowed) {
        safe = false;
      }
    }
    if (safe) {
      if (!kept.empty()) {
        kept.push_back('&');
      }
      kept += part;
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  std::string href = "?";
  if (!kept.empty()) {
    href += kept;
    href.push_back('&');
  }
  href += "lang=";
  href += other_locale;
  return href;
}

std::string verdict_label(std::string_view verdict, std::string_view locale) {
  const auto& text = strings(locale);
  if (verdict == "ok") {
    return std::string(text.verdict_ok);
  }
  if (verdict == "wrong_answer") {
    return std::string(text.verdict_wrong_answer);
  }
  if (verdict == "wrong_format") {
    return std::string(text.verdict_wrong_format);
  }
  if (verdict == "partially_correct") {
    return std::string(text.verdict_partially_correct);
  }
  if (verdict == "failed") {
    return std::string(text.verdict_failed);
  }
  if (verdict == "check_failed") {
    return std::string(text.verdict_check_failed);
  }
  if (verdict == "time_limit_exceeded") {
    return std::string(text.verdict_time_limit);
  }
  if (verdict == "memory_limit_exceeded") {
    return std::string(text.verdict_memory_limit);
  }
  if (verdict == "runtime_error") {
    return std::string(text.verdict_runtime_error);
  }
  if (verdict == "compilation_error") {
    return std::string(text.verdict_compilation_error);
  }
  if (verdict == "output_limit_exceeded") {
    return std::string(text.verdict_output_limit);
  }
  if (verdict == "security_violation") {
    return std::string(text.verdict_security_violation);
  }
  if (verdict == "system_failed") {
    return std::string(text.verdict_system_failed);
  }
  if (verdict == "pending") {
    return std::string(text.verdict_pending);
  }
  return std::string(text.verdict_unknown);
}

std::string language_label(std::string_view language) {
  if (language == "cpp" || language == "c++") {
    return "C++";
  }
  if (language == "cpp11") {
    return "C++11";
  }
  if (language == "cpp14") {
    return "C++14";
  }
  if (language == "cpp17") {
    return "C++17";
  }
  if (language == "cpp20") {
    return "C++20";
  }
  if (language == "cpp23") {
    return "C++23";
  }
  if (language == "c" || language == "c17") {
    return "C";
  }
  if (language == "python" || language == "python3_cpython") {
    return "Python";
  }
  if (language == "python3_pypy") {
    return "PyPy";
  }
  if (language == "java" || language == "java_lts") {
    return "Java";
  }
  if (language == "rust") {
    return "Rust";
  }
  return "Other language";
}

std::string difficulty_label(std::string_view difficulty, std::string_view locale) {
  const auto& text = strings(locale);
  if (difficulty == "easy") {
    return std::string(text.difficulty_easy);
  }
  if (difficulty == "medium") {
    return std::string(text.difficulty_medium);
  }
  if (difficulty == "hard") {
    return std::string(text.difficulty_hard);
  }
  return std::string(text.difficulty_unrated);
}

std::string normalized_content_language(std::string_view declared) {
  return declared == "th" ? "th" : "en";
}

Html page_shell(const PageShellOptions& options, const Html& body) {
  const auto& text = strings(options.locale);
  Html skip = element("a",
                      {attr("class", "sr-only focus:not-sr-only focus:absolute focus:left-2 "
                                     "focus:top-2 focus:z-50 focus:rounded focus:bg-base-200 focus:p-3"),
                       attr("href", "#main")},
                      {text_node(text.skip_to_content)});
  Html nav = top_nav(options);
  Html main = element(
      "main",
      {attr("id", "main"), attr("class", "mx-auto max-w-5xl px-4 py-8"), attr("tabindex", "-1")},
      {body});
  Html footer = element("footer", {attr("class", "mx-auto max-w-5xl px-4 py-8 text-sm")},
                        {text_node(text.footer_brand)});
  Html body_tag =
      element("body",
              {attr("class", "min-h-dvh bg-base-100 text-base-content font-mono text-base leading-normal")},
              {skip, nav, main, footer});
  Html document = html::document_type();
  document += element("html",
                      {attr("lang", std::string(catalog_locale(options.locale))),
                       attr("data-theme", "cms")},
                      {head_section(options), body_tag});
  return document;
}

Html top_nav(const PageShellOptions& options) {
  const auto& text = strings(options.locale);
  Html brand = element(
      "a", {attr("href", localized_href("/", options.locale)),
            attr("class", "font-semibold tracking-tight")},
      {text_node(text.footer_brand)});
  auto nav_link = [&options](std::string_view path, std::string_view label,
                             std::string_view key) {
    std::vector<html::Attribute> attrs{attr("href", localized_href(path, options.locale)),
                                       attr("class", "nav-link")};
    if (options.active_nav == key) {
      attrs.push_back(attr("aria-current", "page"));
    }
    return element("a", attrs, {text_node(label)});
  };
  std::vector<Html> nav_children;
  if (options.is_signed_in) {
    nav_children.push_back(nav_link("/tasks", text.nav_tasks, "tasks"));
    nav_children.push_back(nav_link("/classrooms", text.nav_classrooms, "classrooms"));
    if (options.is_admin) {
      nav_children.push_back(nav_link("/admin", text.nav_admin, "admin"));
    }
  }
  const std::string other_locale = options.locale == "th" ? "en" : "th";
  std::vector<html::Attribute> switch_attrs{
      attr("href", language_switch_href(options.query, other_locale)), attr("class", "nav-link"),
      attr("hreflang", other_locale)};
  if (other_locale == "th") {
    switch_attrs.push_back(attr("lang", "th"));
  }
  nav_children.push_back(
      element("a", switch_attrs, {text_node(other_locale == "th" ? "ภาษาไทย" : "English")}));
  if (options.is_signed_in) {
    Html sign_out = element(
        "form",
        {attr("method", "post"), attr("action", localized_href("/auth/sign-out", options.locale)),
         attr("class", "inline")},
        {void_element("input", {attr("type", "hidden"), attr("name", "csrf_token"),
                                attr("value", options.csrf_token)}),
         element("button", {attr("type", "submit"), attr("class", "btn btn-ghost btn-sm")},
                 {text_node(text.sign_out)})});
    Html name = element("span", {attr("class", "nav-user text-sm")},
                        {text_node(options.display_name)});
    nav_children.push_back(
        element("div", {attr("class", "flex items-center gap-2")}, {name, sign_out}));
  } else {
    nav_children.push_back(element(
        "a",
        {attr("href", localized_href("/auth/sign-in", options.locale)),
         attr("class", "btn btn-primary btn-sm")},
        {text_node(text.sign_in)}));
  }
  Html nav = element("nav",
                     {attr("aria-label", std::string(text.primary_nav)),
                      attr("class", "ms-auto flex flex-wrap items-center gap-3 text-sm")},
                     nav_children);
  return element("header",
                 {attr("class", "navbar site-header mx-auto max-w-5xl gap-4 border-b border-base-300 px-4")},
                 {element("div", {attr("class", "flex flex-col")}, {brand}), nav});
}

Html alert(AlertTone tone, std::string_view message) {
  const char* class_name = "alert alert-info";
  const char* role = "status";
  switch (tone) {
    case AlertTone::info:
      break;
    case AlertTone::warning:
      class_name = "alert alert-warning";
      break;
    case AlertTone::error:
      class_name = "alert alert-error";
      role = "alert";
      break;
  }
  return element("div", {attr("class", class_name), attr("role", role), attr("tabindex", "-1")},
                 {text_node(message)});
}

Html button(std::string_view label, std::string_view type, std::string_view variant) {
  return element("button", {attr("type", std::string(type)),
                            attr("class", "btn btn-" + std::string(variant))},
                 {text_node(label)});
}

Html form_input(const InputModel& model) {
  std::vector<html::Attribute> attrs{attr("id", model.id), attr("name", model.name),
                                     attr("type", model.type), attr("class", "input w-full")};
  if (!model.value.empty()) {
    attrs.push_back(attr("value", model.value));
  }
  if (!model.autocomplete.empty()) {
    attrs.push_back(attr("autocomplete", model.autocomplete));
  }
  if (!model.inputmode.empty()) {
    attrs.push_back(attr("inputmode", model.inputmode));
  }
  if (!model.pattern.empty()) {
    attrs.push_back(attr("pattern", model.pattern));
  }
  if (model.maxlength > 0) {
    attrs.push_back(attr("maxlength", std::to_string(model.maxlength)));
  }
  if (model.is_required) {
    attrs.push_back(boolean_attr("required"));
  }
  const std::string described = described_by(model.id, model.help, model.error);
  if (!described.empty()) {
    attrs.push_back(attr("aria-describedby", described));
  }
  if (!model.error.empty()) {
    attrs.push_back(attr("aria-invalid", "true"));
  }
  std::vector<Html> children{
      element("label", {attr("for", model.id), attr("class", "label")},
              {text_node(model.is_required ? model.label + " *" : model.label)}),
      void_element("input", attrs),
  };
  if (!model.help.empty()) {
    children.push_back(element("p", {attr("id", model.id + "-help"), attr("class", "text-xs")},
                               {text_node(model.help)}));
  }
  children.push_back(field_error(model.id, model.error));
  return element("div", {attr("class", "field mb-4")}, children);
}

Html select_field(const SelectModel& model) {
  std::vector<html::Attribute> attrs{attr("id", model.id), attr("name", model.name),
                                     attr("class", "select w-full")};
  const std::string described = described_by(model.id, model.help, model.error);
  if (!described.empty()) {
    attrs.push_back(attr("aria-describedby", described));
  }
  if (!model.error.empty()) {
    attrs.push_back(attr("aria-invalid", "true"));
  }
  std::vector<Html> options;
  for (const auto& [value, label] : model.options) {
    std::vector<html::Attribute> option_attrs{attr("value", value)};
    if (value == model.selected) {
      option_attrs.push_back(boolean_attr("selected"));
    }
    options.push_back(element("option", option_attrs, {text_node(label)}));
  }
  std::vector<Html> children{
      element("label", {attr("for", model.id), attr("class", "label")},
              {text_node(model.label)}),
      element("select", attrs, options),
  };
  if (!model.help.empty()) {
    children.push_back(element("p", {attr("id", model.id + "-help"), attr("class", "text-xs")},
                               {text_node(model.help)}));
  }
  children.push_back(field_error(model.id, model.error));
  return element("div", {attr("class", "field mb-4")}, children);
}

Html textarea_field(const TextareaModel& model) {
  std::vector<html::Attribute> attrs{attr("id", model.id), attr("name", model.name),
                                     attr("rows", std::to_string(model.rows)),
                                     attr("aria-labelledby", model.id + "-label"),
                                     attr("class", model.is_code
                                                        ? "textarea w-full font-mono text-sm"
                                                        : "textarea w-full"),
                                     attr("spellcheck", model.is_code ? "false" : "true")};
  if (model.is_code) {
    attrs.push_back(attr("autocapitalize", "off"));
    attrs.push_back(attr("autocorrect", "off"));
  }
  if (model.is_read_only) {
    attrs.push_back(boolean_attr("readonly"));
  }
  const std::string described = described_by(model.id, model.help, model.error);
  if (!described.empty()) {
    attrs.push_back(attr("aria-describedby", described));
  }
  if (!model.error.empty()) {
    attrs.push_back(attr("aria-invalid", "true"));
  }
  std::vector<Html> children{
      element("label", {attr("id", model.id + "-label"), attr("for", model.id),
                        attr("class", "label")},
              {text_node(model.label)}),
      element("textarea", attrs, {text_node(model.value)}),
  };
  if (!model.help.empty()) {
    children.push_back(element("p", {attr("id", model.id + "-help"), attr("class", "text-xs")},
                               {text_node(model.help)}));
  }
  children.push_back(field_error(model.id, model.error));
  return element("div", {attr("class", "field mb-4")}, children);
}

Html table(const TableModel& model) {
  if (model.rows.empty()) {
    return empty_state(model.caption.empty() ? "No rows" : model.caption,
                       model.empty_message.empty() ? "Nothing to show yet." : model.empty_message);
  }
  std::vector<Html> header_cells;
  for (const std::string& header : model.headers) {
    header_cells.push_back(element("th", {attr("scope", "col")}, {text_node(header)}));
  }
  std::vector<Html> body_rows;
  for (const auto& row : model.rows) {
    std::vector<Html> cells;
    for (const std::string& cell : row) {
      cells.push_back(element("td", {}, {text_node(cell)}));
    }
    body_rows.push_back(element("tr", {}, cells));
  }
  std::vector<Html> children;
  if (!model.caption.empty()) {
    children.push_back(element("caption", {attr("class", "text-left text-sm")},
                               {text_node(model.caption)}));
  }
  children.push_back(element("thead", {}, {element("tr", {}, header_cells)}));
  children.push_back(element("tbody", {}, body_rows));
  return element("div", {attr("class", "table-wrap")},
                 {element("table", {attr("class", "table w-full")}, children)});
}

Html empty_state(std::string_view title, std::string_view message) {
  return element("div", {attr("class", "rounded border border-base-300 p-6 text-center")},
                 {element("p", {attr("class", "font-semibold")}, {text_node(title)}),
                  element("p", {attr("class", "text-sm")}, {text_node(message)})});
}

Html badge(std::string_view text, std::string_view tone) {
  return element("span", {attr("class", "badge " + tone_class(tone))}, {text_node(text)});
}

Html card(std::string_view title, const Html& body, std::string_view lang) {
  return element("article", {attr("class", "card rounded border border-base-300 p-4")},
                 {element("h2", {attr("class", "text-lg"), attr("lang", std::string(lang))},
                          {text_node(title)}),
                  body});
}

Html statement_block(const TrustedHtml& statement, std::string_view lang) {
  return element("article",
                 {attr("class", "statement mt-6"), attr("lang", std::string(lang))},
                 {Html(statement)});
}

Html math_element(std::string_view display, const Html& children) {
  if (display != "inline" && display != "block") {
    throw std::invalid_argument("MathML display must be inline or block");
  }
  return element("math", {attr("display", std::string(display))}, {children});
}

Html math_mi(std::string_view text) { return element("mi", {}, {text_node(text)}); }

Html math_mn(std::string_view text) { return element("mn", {}, {text_node(text)}); }

Html math_mo(std::string_view text) { return element("mo", {}, {text_node(text)}); }

Html math_mrow(const std::vector<Html>& children) { return element("mrow", {}, children); }

Html math_mfrac(const Html& numerator, const Html& denominator) {
  return element("mfrac", {}, {numerator, denominator});
}

Html math_msqrt(const Html& radicand) { return element("msqrt", {}, {radicand}); }

Html editor_island(std::string_view field_id) {
  return element("div",
                 {attr("data-island", "editor"), attr("data-field", std::string(field_id)),
                  boolean_attr("hidden")},
                 {});
}

Html verdict_panel(std::string_view stream_url, const std::vector<TestCaseResult>& tests,
                   std::string_view locale) {
  const auto& text = strings(locale);
  std::vector<Html> children{
      element("h2", {attr("class", "text-lg")}, {text_node(text.verdict)}),
  };
  if (tests.empty()) {
    const bool has_stream = !stream_url.empty();
    children.push_back(element("p", {attr("class", "opacity-70"), attr("data-verdict-status", "true")},
                               {text_node(has_stream ? text.waiting_judge : text.submit_to_see)}));
  } else {
    TableModel model;
    model.caption = std::string(text.verdict_tests);
    model.headers = {std::string(text.column_test), std::string(text.column_verdict),
                     std::string(text.column_time), std::string(text.column_memory)};
    for (const TestCaseResult& test : tests) {
      model.rows.push_back({std::string(text.test_prefix) + std::to_string(test.index),
                            verdict_label(test.verdict, locale),
                            std::to_string(test.time_ms), std::to_string(test.memory_kb)});
    }
    children.push_back(table(model));
  }
  return element("section",
                 {attr("id", "verdict-panel"), attr("class", "mt-6"), attr("aria-live", "polite"),
                  attr("data-stream", std::string(stream_url)),
                  attr("data-locale", std::string(catalog_locale(locale)))},
                 children);
}

Html submission_form(const SubmissionFormModel& model) {
  const auto& text = strings(model.locale);
  std::vector<std::pair<std::string, std::string>> language_options;
  for (const std::string& language : model.languages) {
    language_options.emplace_back(language, language_label(language));
  }
  SelectModel language_select;
  language_select.id = "language";
  language_select.name = "language";
  language_select.label = std::string(text.language);
  language_select.options = std::move(language_options);
  language_select.selected = model.language;

  TextareaModel source_field;
  source_field.id = "source";
  source_field.name = "source";
  source_field.label = std::string(text.source_code);
  source_field.value = model.starter_source;
  source_field.rows = 16;
  source_field.is_code = true;
  source_field.help = std::string(text.source_help);

  std::vector<Html> children;
  if (!model.error.empty()) {
    children.push_back(alert(AlertTone::error, model.error));
  }
  children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "csrf_token"),
                                           attr("value", model.csrf_token)}));
  children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "task_slug"),
                                           attr("value", model.task_slug)}));
  children.push_back(void_element("input", {attr("type", "hidden"), attr("name", "idempotency_key"),
                                           attr("value", "")}));
  children.push_back(select_field(language_select));
  children.push_back(textarea_field(source_field));
  children.push_back(editor_island("source"));
  children.push_back(element("button", {attr("type", "submit"), attr("class", "btn btn-primary mt-3")},
                            {text_node(text.submit)}));
  return element("form",
                 {attr("id", "submission-form"), attr("method", "post"),
                  attr("action", localized_href("/submissions", model.locale)),
                  attr("class", "submission-form mt-8"),
                  attr("hx-post", localized_href("/submissions", model.locale)),
                  attr("hx-target", "#verdict-panel"), attr("hx-swap", "outerHTML")},
                 children);
}

Html task_card(const TaskSummary& task, std::string_view locale) {
  const auto& text = strings(locale);
  const std::string href =
      localized_href("/tasks/" + url_encode(task.slug), locale);
  const std::string title_lang = task.language.empty() ? std::string(locale) : task.language;
  Html title = element("a", {attr("href", href), attr("class", "link link-hover"),
                             attr("lang", title_lang)},
                       {text_node(task.title)});
  std::vector<Html> meta{
      badge(std::string(text.difficulty_prefix) + difficulty_label(task.difficulty, locale),
            "neutral"),
      badge(std::string(text.rating_prefix) + std::to_string(task.rating), "neutral")};
  if (task.is_solved) {
    meta.push_back(badge(text.solved, "ok"));
  }
  for (const std::string& tag : task.tags) {
    meta.push_back(badge(std::string(text.tag_prefix) + tag, "neutral"));
  }
  return element("article", {attr("class", "card rounded border border-base-300 p-4")},
                 {element("h2", {attr("class", "text-base")}, {title}),
                  element("div", {attr("class", "mt-2 flex flex-wrap gap-2")}, meta)});
}

Html classroom_tabs(std::string_view classroom_id, std::string_view active,
                    std::string_view locale) {
  const auto& text = strings(locale);
  const std::string base = "/classrooms/" + url_encode(classroom_id) + "/";
  const std::vector<std::pair<std::string, std::string>> tabs = {
      {"stream", std::string(text.tab_stream)},
      {"assignments", std::string(text.tab_assignments)},
      {"people", std::string(text.tab_people)},
      {"grades", std::string(text.tab_grades)},
      {"similarity", std::string(text.tab_similarity)}};
  std::vector<Html> links;
  for (const auto& [key, label] : tabs) {
    std::vector<html::Attribute> attrs{attr("href", localized_href(base + key, locale)),
                                       attr("class", "tab")};
    if (key == active) {
      attrs.push_back(attr("aria-current", "page"));
    }
    links.push_back(element("a", attrs, {text_node(label)}));
  }
  return element("nav",
                 {attr("aria-label", std::string(text.classroom_sections)),
                  attr("class", "tabs mb-6")},
                 links);
}

Html paragraph(std::string_view text) { return element("p", {}, {text_node(text)}); }

Html link(std::string_view href, std::string_view label) {
  return element("a", {attr("href", std::string(href)), attr("class", "link link-hover")},
                 {text_node(label)});
}

Html preformatted(std::string_view text) {
  return element(
      "pre",
      {attr("class", "overflow-x-auto rounded border border-base-300 bg-base-200 p-3 text-sm")},
      {text_node(text)});
}

}  // namespace cms::gateway::ui
