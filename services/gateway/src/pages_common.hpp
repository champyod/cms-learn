#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/components.hpp>
#include <cms/gateway/messages.hpp>
#include <cms/gateway/pages.hpp>
#include <cms/gateway/url.hpp>

namespace cms::gateway::pages::detail {

inline ui::PageShellOptions shell_options(const SessionActor& actor, std::string_view locale,
                                          std::string_view title, std::string_view active_nav,
                                          std::vector<std::string> scripts = {},
                                          std::string_view raw_query = "") {
  ui::PageShellOptions options;
  options.title = std::string(title) + " - CMS Learn";
  options.locale = locale == "th" ? "th" : "en";
  options.display_name = actor.display_name;
  options.csrf_token = actor.csrf_token;
  options.active_nav = std::string(active_nav);
  options.is_signed_in = !actor.principal_id.empty();
  options.is_admin = actor.kind == ActorKind::admin;
  options.query = std::string(raw_query);
  options.scripts = std::move(scripts);
  return options;
}

inline ui::Html heading(std::string_view text, std::string_view lang = "en") {
  return ui::Html(html::element(
      "h1", {html::attr("class", "text-xl"), html::attr("lang", std::string(lang))},
      {ui::Html(text)}));
}

inline ui::Html section_heading(std::string_view text, std::string_view lang = "en") {
  return ui::Html(html::element(
      "h2", {html::attr("class", "mt-6 text-lg"), html::attr("lang", std::string(lang))},
      {ui::Html(text)}));
}

inline std::string safe_next(std::string_view next) {
  return safe_local_path_value(next);
}

inline std::string format_timestamp(std::string_view raw, std::string_view locale = "en") {
  if (raw.empty()) {
    return locale == "th" ? "ยังไม่กำหนดเวลา" : "Not scheduled";
  }
  std::string out(raw);
  if (out.size() >= 19 && out[16] == ':' && out.substr(16, 3) == ":00") {
    out.erase(16, 3);
  }
  const std::size_t t = out.find('T');
  if (t != std::string::npos) {
    out[t] = ' ';
  }
  if (out.ends_with('Z')) {
    out.resize(out.size() - 1);
    out += " UTC";
  }
  return out;
}

inline std::string language_of(std::string_view locale) {
  return locale == "th" ? "th" : "en";
}

inline std::string state_label(std::string_view state, std::string_view locale = "en") {
  const auto& text = ui::strings(locale);
  if (state == "queued") {
    return std::string(text.state_queued);
  }
  if (state == "running") {
    return std::string(text.state_running);
  }
  if (state == "finished") {
    return std::string(text.state_finished);
  }
  if (state == "failed") {
    return std::string(text.state_failed);
  }
  return std::string(text.state_pending);
}


}  // namespace cms::gateway::pages::detail
