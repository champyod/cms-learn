#include <cms/api/web.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <exception>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <inja/inja.hpp>

namespace cms::api {
namespace {

constexpr std::string_view THAI = "th";
constexpr std::string_view ENGLISH = "en";

/// The navigation and footer words the shell needs in both languages. Kept here rather than in a template
/// so one call site decides what a missing word falls back to.
struct Words {
  std::string_view curriculum;
  std::string_view tasks;
  std::string_view settings;
  std::string_view sign_in;
  std::string_view notice;
  std::string_view heading;
  std::string_view lede;
  std::string_view band;
  std::string_view start;
  std::string_view empty;
  std::string_view limit_label;
  std::string_view used_memory_label;
  std::string_view reserved_memory_label;
  std::string_view example_label;
  std::string_view source_label;
  std::string_view submit_label;
  std::string_view verdict_pending;
  std::string_view list_heading;
  std::string_view list_lede;
  std::string_view level;
  std::string_view any_level;
  std::string_view topics;
  std::string_view apply;
  std::string_view current;
  std::string_view difficulty;
  std::string_view all_topics;
  std::string_view no_task;
  std::string_view stage;
  std::string_view progress_heading;
  std::string_view progress_lede;
  std::string_view attempted;
  std::string_view solved;
  std::string_view untried;
  std::string_view topic_heading;
  std::string_view no_threshold;
  std::string_view nothing_yet;
  std::string_view latest;
};

constexpr Words THAI_WORDS{.curriculum = "หลักสูตร",
                           .tasks = "แบบฝึกหัดทั้งหมด",
                           .settings = "ตั้งค่า",
                           .sign_in = "เข้าสู่ระบบ",
                           .notice = "เนื้อหาภาษาไทยและอังกฤษอยู่ในหน้าเดียวกัน",
                           .heading = "หลักสูตร",
                           .lede = "เลือกเส้นทางและเริ่มจากขั้นที่ตรงกับคุณ",
                           .band = "ระดับความยาก",
                           .start = "เริ่มขั้นนี้",
                           .empty = "ยังไม่มีหลักสูตร",
                           .limit_label = "ขีดจำกัด",
                           .used_memory_label = "ใช้จริง",
                           .reserved_memory_label = "ที่จองไว้",
                           .example_label = "ตัวอย่าง",
                           .source_label = "โค้ดของคุณ",
                           .submit_label = "ส่งคำตอบ",
                           .verdict_pending = "ยังไม่มีผลการตรวจ",
                           .list_heading = "แบบฝึกหัดทั้งหมด",
                           .list_lede = "กรองตามระดับและหัวข้อ เลือกได้หลายหัวข้อพร้อมกัน",
                           .level = "ระดับ",
                           .any_level = "ทุกระดับ",
                           .topics = "หัวข้อ",
                           .apply = "กรอง",
                           .current = "กำลังกรอง",
                           .difficulty = "ความยาก",
                           .all_topics = "ทุกหัวข้อ",
                           .no_task = "ไม่มีแบบฝึกหัดที่ตรงกับตัวกรองนี้",
                           .stage = "ขั้น",
                           .progress_heading = "ความคืบหน้า",
                           .progress_lede = "ทุกตัวเลขในหน้านี้มาจากแถวที่บันทึกไว้จริง",
                           .attempted = "กำลังทำ",
                           .solved = "ผ่านแล้ว",
                           .untried = "ยังไม่เคยลอง",
                           .topic_heading = "หัวข้อ",
                           .no_threshold =
                               "หัวข้อที่ยังไม่เคยลองไม่ใช่หัวข้อที่อ่อนแอ เพราะยังไม่มีเกณฑ์ใดในระบบ"
                               "ที่ตัดสินว่าอ่อนหรือแข็ง",
                           .nothing_yet = "ยังไม่มีการส่งใด ๆ",
                           .latest = "ล่าสุด"};

constexpr Words ENGLISH_WORDS{.curriculum = "Curriculum",
                              .tasks = "All tasks",
                              .settings = "Settings",
                              .sign_in = "Sign in",
                              .notice = "Thai and English share one page",
                              .heading = "Curriculum",
                              .lede = "Pick a route and start at the stage that fits you",
                              .band = "Difficulty",
                              .start = "Start this stage",
                              .empty = "No curriculum yet",
                              .limit_label = "Limits",
                              .used_memory_label = "used",
                              .reserved_memory_label = "reserved",
                              .example_label = "Example",
                              .source_label = "Your code",
                              .submit_label = "Submit",
                              .verdict_pending = "No verdict yet",
                              .list_heading = "All tasks",
                              .list_lede = "Filter by level and topic; more than one topic at a time",
                              .level = "Level",
                              .any_level = "Any level",
                              .topics = "Topics",
                              .apply = "Filter",
                              .current = "Filtering by",
                              .difficulty = "Difficulty",
                              .all_topics = "All topics",
                              .no_task = "No task matches these filters",
                              .stage = "Stage",
                              .progress_heading = "Progress",
                              .progress_lede = "Every number here comes from a stored row",
                              .attempted = "Attempted",
                              .solved = "Solved",
                              .untried = "Untried",
                              .topic_heading = "Topics",
                              .no_threshold =
                                  "A topic never attempted is not a weak topic: nothing in this system "
                                  "sets a threshold that would make it one",
                              .nothing_yet = "No submissions yet",
                              .latest = "Latest"};

auto lower(std::string_view text) -> std::string {
  auto result = std::string{};
  result.reserve(text.size());
  for (const auto character : text) {
    result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
  }
  return result;
}

/// Every dictionary the shell knows; English is the base, and each other language is an entry here.
constexpr std::array<std::pair<std::string_view, const Words*>, 1> WORD_DICTIONARIES{{
    {THAI, &THAI_WORDS},
}};

auto words_for(const Locale& locale) -> const Words& {
  for (const auto& [tag, words] : WORD_DICTIONARIES) {
    if (locale.code == tag) {
      return *words;
    }
  }
  return ENGLISH_WORDS;
}

/// The language's own name, shown in the switch link. Thai first; a tag the table does not know is its own name.
constexpr std::array<std::pair<std::string_view, std::string_view>, 2> LANGUAGE_NAMES{{
    {THAI, "Thai"},
    {ENGLISH, "English"},
}};

auto language_name(std::string_view tag) -> std::string {
  for (const auto& [code, name] : LANGUAGE_NAMES) {
    if (tag == code) {
      return std::string{name};
    }
  }
  return std::string{tag};
}

/// The canonical link a page model carries: the site's public origin joined to the page's own path, or
/// empty when the operator has set no base URL. One helper so every model appends its path the same way.
auto with_canonical(nlohmann::json data, std::string_view site_base_url, std::string_view path)
    -> nlohmann::json {
  if (!site_base_url.empty()) {
    data["canonical_href"] = std::string{site_base_url} + std::string{path};
    data["has_canonical"] = true;
  } else {
    data["canonical_href"] = "";
    data["has_canonical"] = false;
  }
  return data;
}

/// Component-wise, so `/srv/web` does not admit `/srv/webevil`, and a candidate that is the root itself is
/// not inside it: a directory is not an asset.
auto is_inside(const std::filesystem::path& root, const std::filesystem::path& candidate) -> bool {
  auto root_part = root.begin();
  auto candidate_part = candidate.begin();
  for (; root_part != root.end(); ++root_part, ++candidate_part) {
    if (candidate_part == candidate.end() || *candidate_part != *root_part) {
      return false;
    }
  }
  return candidate_part != candidate.end();
}

}  // namespace

auto choose_locale(std::string_view query_language, std::string_view accept_language,
                    std::string_view default_locale, std::string_view declared_locales) -> Locale {
  auto declared = std::vector<std::string>{};
  auto part = std::string{};
  for (const auto character : declared_locales) {
    if (character != ',') {
      part.push_back(character);
      continue;
    }
    const auto begin = part.find_first_not_of(" \t");
    if (begin != std::string::npos) {
      declared.push_back(lower(part.substr(begin, part.find_last_not_of(" \t") - begin + 1)));
    }
    part.clear();
  }
  const auto begin = part.find_first_not_of(" \t");
  if (begin != std::string::npos) {
    declared.push_back(lower(part.substr(begin, part.find_last_not_of(" \t") - begin + 1)));
  }
  if (declared.empty()) {
    declared = {std::string{ENGLISH}};
  }

  const auto match_declared = [&](std::string_view token) -> std::optional<std::string> {
    for (const auto& tag : declared) {
      if (token == tag || token.starts_with(tag + "-")) {
        return tag;
      }
    }
    return std::nullopt;
  };
  const auto requested = [&] {
    const auto query = lower(query_language);
    if (!query.empty()) {
      if (const auto matched = match_declared(query)) {
        return *matched;
      }
      return std::string{};
    }
    // The Accept-Language list is ordered by preference: take each tag in order, before the ";q=" weight,
    // and stop at the first one the site declares.
    auto rest = accept_language;
    while (!rest.empty()) {
      const auto comma = rest.find(',');
      auto token = rest.substr(0, comma);
      rest = comma == std::string::npos ? std::string_view{} : rest.substr(comma + 1);
      const auto semicolon = token.find(';');
      if (semicolon != std::string_view::npos) {
        token = token.substr(0, semicolon);
      }
      const auto first = token.find_first_not_of(" \t");
      if (first == std::string_view::npos) {
        continue;
      }
      const auto last = token.find_last_not_of(" \t");
      if (const auto matched = match_declared(lower(token.substr(first, last - first + 1)))) {
        return *matched;
      }
    }
    return std::string{};
  }();
  auto chosen = requested;
  if (chosen.empty()) {
    const auto default_tag = lower(default_locale);
    const auto english_tag = std::string{ENGLISH};
    if (std::find(declared.begin(), declared.end(), default_tag) != declared.end()) {
      chosen = default_tag;
    } else if (std::find(declared.begin(), declared.end(), english_tag) != declared.end()) {
      chosen = english_tag;
    } else {
      chosen = declared.front();
    }
  }
  auto other = chosen;
  for (const auto& tag : declared) {
    if (tag != chosen) {
      other = tag;
      break;
    }
  }
  return Locale{.code = chosen, .other = other};
}

auto label(const Locale& locale, std::string_view english,
           std::initializer_list<LocalizedText> translations) -> std::string {
  for (const auto& translation : translations) {
    if (translation.tag == locale.code && !translation.text.empty()) {
      return std::string{translation.text};
    }
  }
  if (!english.empty()) {
    return std::string{english};
  }
  for (const auto& translation : translations) {
    if (!translation.text.empty()) {
      return std::string{translation.text};
    }
  }
  return {};
}

/// The shell fields every page fills the same way: locale, the language switch, the site name, the tagline,
/// navigation and footer. One function so a second page cannot present a different shell than the first.
auto shell_model(const Locale& locale, std::string_view site_name, const LevelView& levels,
                 std::string_view site_tagline, std::string_view site_base_url,
                 std::string_view site_contact_email) -> nlohmann::json {
  const auto& words = words_for(locale);

  auto data = nlohmann::json{};
  data["locale"] = locale.code;
  data["other_locale"] = locale.other;
  data["other_locale_label"] = language_name(locale.other);
  data["site_name"] = std::string{site_name};
  data["site_tagline"] = std::string{site_tagline};
  data["has_tagline"] = !site_tagline.empty();
  data["site_base_url"] = std::string{site_base_url};
  data["has_site_base_url"] = !site_base_url.empty();
  data["contact_email"] = std::string{site_contact_email};
  data["has_contact_email"] = !site_contact_email.empty();
  data["contact_href"] =
      site_contact_email.empty() ? std::string{} : std::string{"mailto:"} + std::string{site_contact_email};
  data["is_signed_in"] = false;
  data["nav"] = {{"curriculum", std::string{words.curriculum}},
                 {"tasks", std::string{words.tasks}},
                 {"settings", std::string{words.settings}},
                 {"level", std::string{words.level}},
                 {"sign_in", std::string{words.sign_in}}};
  data["footer"] = {{"notice", std::string{words.notice}}};

  // The meter is the shell's: the four rungs, the one this learner has chosen, and whether the request
  // carries a learner at all. A page cannot offer a different control because every page reads this.
  data["levels"] = nlohmann::json::array();
  data["level_name"] = std::string{};
  for (const auto& rung : levels.rungs) {
    const auto title = label(locale, rung.title_en, {{"th", rung.title_th}});
    const auto is_current = !levels.current_id.empty() && rung.id == levels.current_id;
    if (is_current) {
      data["level_name"] = title;
    }
    data["levels"].push_back(
        {{"id", rung.id},
         {"title", title},
         {"band", std::to_string(rung.difficulty_min) + "\u2013" +
                      std::to_string(rung.difficulty_max)},
         {"value", std::to_string(rung.difficulty_min) + "-" +
                       std::to_string(rung.difficulty_max)},
         {"is_current", is_current}});
  }
  data["has_level_meter"] = levels.is_learner && !levels.rungs.empty();
  data["has_level_name"] = !levels.current_id.empty();
  data["any_level_label"] = std::string{words.any_level};
  return data;
}


auto home_model(const Locale& locale, const std::vector<bank::Track>& tracks,
                std::string_view site_name, const LevelView& levels,
                std::string_view site_tagline, std::string_view site_base_url,
                std::string_view site_contact_email) -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = with_canonical(
      shell_model(locale, site_name, levels, site_tagline, site_base_url, site_contact_email),
      site_base_url, "/");
  data["heading"] = std::string{words.heading};
  data["lede"] = std::string{words.lede};
  data["band_label"] = std::string{words.band};
  data["start_label"] = std::string{words.start};
  data["empty_label"] = std::string{words.empty};

  data["tracks"] = nlohmann::json::array();
  for (const auto& track : tracks) {
    auto entry = nlohmann::json{};
    entry["id"] = track.id;
    entry["title"] = label(locale, track.title_en, {{"th", track.title_th}});
    entry["description"] = label(locale, track.description_en, {{"th", track.description_th}});
    entry["stages"] = nlohmann::json::array();
    for (const auto& stage : track.stages) {
      auto listed = nlohmann::json{};
      listed["id"] = stage.id;
      listed["title"] = label(locale, stage.title_en, {{"th", stage.title_th}});
      listed["difficulty_min"] = stage.difficulty_min;
      listed["difficulty_max"] = stage.difficulty_max;
      listed["tags"] = stage.tags;
      entry["stages"].push_back(std::move(listed));
    }
    data["tracks"].push_back(std::move(entry));
  }
  return data;
}

auto task_model(const Locale& locale, const TaskPage& task, std::string_view site_name,
                const LevelView& levels, std::string_view site_tagline,
                std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = with_canonical(
      shell_model(locale, site_name, levels, site_tagline, site_base_url, site_contact_email),
      site_base_url, std::string{"/tasks/"} + task.id);
  data["example_label"] = std::string{words.example_label};
  data["source_label"] = std::string{words.source_label};
  data["submit_label"] = std::string{words.submit_label};
  data["verdict_pending"] = std::string{words.verdict_pending};
  data["submit_action"] = "/tasks/" + task.id + "/submit";
  data["verdict_stream_url"] = "/tasks/" + task.id + "/verdict/stream";
  data["task"] = {{"title", label(locale, task.title_en, {{"th", task.title_th}})},
                  {"limit_label", std::string{words.limit_label}},
                  {"time_ms", task.time_limit_ms},
                  {"used_memory_label", std::string{words.used_memory_label}},
                  {"memory_used_mb", task.memory_used_limit_mb},
                  {"reserved_memory_label", std::string{words.reserved_memory_label}},
                  {"memory_reserved_mb", task.memory_reserved_limit_mb},
                  {"statement", label(locale, task.statement_en, {{"th", task.statement_th}})},
                  {"example_input", task.example_input},
                  {"example_output", task.example_output},
                  {"starter_source", ""}};
  return data;
}

auto task_list_model(const Locale& locale, const TaskListPage& page,
                     const std::vector<bank::Topic>& vocabulary, std::string_view site_name,
                     const LevelView& levels, std::string_view site_tagline,
                     std::string_view site_base_url, std::string_view site_contact_email)
    -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = with_canonical(
      shell_model(locale, site_name, levels, site_tagline, site_base_url, site_contact_email),
      site_base_url, "/tasks");
  data["heading"] = std::string{words.list_heading};
  data["lede"] = std::string{words.list_lede};
  data["level_label"] = std::string{words.level};
  data["any_level_label"] = std::string{words.any_level};
  data["topics_label"] = std::string{words.topics};
  data["apply_label"] = std::string{words.apply};
  data["current_label"] = std::string{words.current};
  data["difficulty_label"] = std::string{words.difficulty};
  data["empty_label"] = std::string{words.no_task};
  data["level_min"] = page.level_min;
  data["level_max"] = page.level_max;
  // The filter and the meter share one vocabulary: the rungs come from the shell model, so a band the
  // meter cannot show is a band the list cannot filter by.
  for (auto& rung : data["levels"]) {
    rung["is_chosen"] = page.level_min != 0 && page.level_max != 0 &&
                        rung["value"] == (std::to_string(page.level_min) + "-" +
                                          std::to_string(page.level_max));
  }
  data["has_stage"] = !page.stage_track.empty();
  data["stage_track"] = page.stage_track;
  data["stage_id"] = page.stage_id;
  data["stage_note"] =
      page.stage_track.empty()
          ? std::string{}
          : std::string{words.stage} + ": " +
                label(locale, page.stage_title_en, {{"th", page.stage_title_th}});

  auto chosen = std::string{};
  auto listed = nlohmann::json::array();
  for (const auto& topic : vocabulary) {
    const auto topic_label = label(locale, topic.label_en, {{"th", topic.label_th}});
    listed.push_back({{"id", topic.id}, {"label", topic_label}});
    if (std::find(page.topics.begin(), page.topics.end(), topic.id) != page.topics.end()) {
      if (!chosen.empty()) {
        chosen += ", ";
      }
      chosen += topic_label;
    }
  }
  // The rung the request filters by, named from the same list the meter draws: one vocabulary, two uses.
  data["filter_level_name"] =
      page.level_min == 0
          ? std::string{words.any_level}
          : [&] {
              const auto value = std::to_string(page.level_min) + "-" + std::to_string(page.level_max);
              for (const auto& rung : levels.rungs) {
                if (std::to_string(rung.difficulty_min) + "-" +
                        std::to_string(rung.difficulty_max) ==
                    value) {
                  return label(locale, rung.title_en, {{"th", rung.title_th}});
                }
              }
              return std::string{words.any_level};
            }();

  data["topics"] = std::move(listed);
  data["topics_line"] = chosen.empty() ? std::string{words.all_topics} : chosen;
  data["has_tasks"] = !page.tasks.empty();
  data["tasks"] = nlohmann::json::array();
  for (const auto& task : page.tasks) {
    data["tasks"].push_back({{"id", task.id},
                             {"title", label(locale, task.title_en, {{"th", task.title_th}})},
                             {"difficulty", task.difficulty}});
  }
  return data;
}

auto progress_model(const Locale& locale, const ProgressView& view, std::string_view site_name,
                    std::string_view site_tagline, std::string_view site_base_url,
                    std::string_view site_contact_email) -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = with_canonical(
      shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url, site_contact_email),
      site_base_url, "/progress");
  data["heading"] = std::string{words.progress_heading};
  data["lede"] = std::string{words.progress_lede};
  data["attempted_label"] = std::string{words.attempted};
  data["solved_label"] = std::string{words.solved};
  data["untried_label"] = std::string{words.untried};
  data["topic_heading"] = std::string{words.topic_heading};
  data["no_threshold"] = std::string{words.no_threshold};
  data["empty_label"] = std::string{words.nothing_yet};
  data["latest_label"] = std::string{words.latest};
  data["attempted"] = view.attempted;
  data["solved"] = view.solved;
  data["last_attempted_on"] = view.last_attempted_on;
  data["last_solved_on"] = view.last_solved_on;
  data["has_activity"] = view.attempted != 0 || view.solved != 0;
  data["topics"] = nlohmann::json::array();
  data["has_topics"] = !view.topics.empty();
  for (const auto& topic : view.topics) {
    data["topics"].push_back(
        {{"id", topic.id},
         {"label", label(locale, topic.label_en, {{"th", topic.label_th}})},
         {"attempted", topic.attempted},
         {"solved", topic.solved},
         {"is_untried", topic.attempted == 0 && topic.solved == 0}});
  }
  return data;
}

auto policy_model(const Locale& locale, std::string_view site_name, std::string_view retention_notice,
                  std::string_view site_tagline, std::string_view site_base_url,
                  std::string_view site_contact_email) -> nlohmann::json {
  auto data = with_canonical(
      shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url, site_contact_email),
      site_base_url, "/policy");
  data["heading"] =
      label(locale, "Privacy and retention", {{"th", "ความเป็นส่วนตัวและการเก็บข้อมูล"}});
  data["lede"] =
      label(locale, "What happens to a learner's data", {{"th", "ข้อมูลของผู้เรียนได้รับการดูแลอย่างไร"}});
  data["notice"] = std::string{retention_notice};
  return data;
}

auto maintenance_model(const Locale& locale, std::string_view site_name, std::string_view message)
    -> nlohmann::json {
  auto data = nlohmann::json{};
  data["locale"] = locale.code;
  data["site_name"] = std::string{site_name};
  data["heading"] = label(locale, "Under maintenance", {{"th", "ปิดปรับปรุงชั่วคราว"}});
  data["message"] = std::string{message};
  return data;
}

auto render_page(const std::string& template_root, std::string_view page,
                 const nlohmann::json& model) -> Result<std::string> {
  try {
    auto environment = inja::Environment{};
    environment.set_html_autoescape(true);
    environment.set_search_included_templates_in_files(true);
    auto html = environment.render_file(template_root + "/" + std::string{page}, model);
    if (model.is_object() && model.value("has_canonical", false)) {
      const auto link =
          environment.render("<link rel=\"canonical\" href=\"{{ canonical_href }}\"/>", model);
      const auto head_end = html.find("</head>");
      if (head_end != std::string::npos) {
        html.insert(head_end, link);
      }
    }
    return html;
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::internal, error.what()));
  }
}

auto render_fragment(std::string_view source, const nlohmann::json& model) -> Result<std::string> {
  try {
    auto environment = inja::Environment{};
    environment.set_html_autoescape(true);
    return environment.render(source, model);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::internal, error.what()));
  }
}

auto verdict_pending_label(const Locale& locale) -> std::string {
  return std::string{words_for(locale).verdict_pending};
}

auto static_file(std::string_view static_root, std::string_view relative)
    -> std::optional<std::string> {
  if (relative.empty()) {
    return std::nullopt;
  }
  auto error = std::error_code{};
  const auto root = std::filesystem::weakly_canonical(std::filesystem::path{static_root}, error);
  if (error) {
    return std::nullopt;
  }
  const auto candidate =
      std::filesystem::weakly_canonical(root / std::filesystem::path{relative}, error);
  if (error || !is_inside(root, candidate)) {
    return std::nullopt;
  }
  if (!std::filesystem::is_regular_file(candidate, error) || error) {
    return std::nullopt;
  }
  return candidate.string();
}

}  // namespace cms::api
