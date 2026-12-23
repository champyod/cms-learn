#include <cms/api/web.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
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

constexpr std::string_view LOCALE_LABEL_THAI = "ไทย";
constexpr std::string_view LOCALE_LABEL_ENGLISH = "English";

constexpr auto DIFFICULTY_SQUARE_COUNT = 5;
constexpr auto DIFFICULTY_FLOOR = 800;
constexpr auto DIFFICULTY_CEILING = 3500;

[[nodiscard]] auto difficulty_squares(std::int32_t difficulty) -> int {
  const auto span = DIFFICULTY_CEILING - DIFFICULTY_FLOOR;
  const auto clamped = std::clamp(difficulty, DIFFICULTY_FLOOR, DIFFICULTY_CEILING);
  const auto step =
      ((clamped - DIFFICULTY_FLOOR) * (DIFFICULTY_SQUARE_COUNT - 1) + span / 2) / span;
  return std::min(DIFFICULTY_SQUARE_COUNT, std::max(1, step + 1));
}

/// The navigation and footer words the shell needs in both languages. Kept here rather than in a template
/// so one call site decides what a missing word falls back to.
struct Words {
  std::string_view curriculum;
  std::string_view tasks;
  std::string_view settings;
  std::string_view sign_in;
  std::string_view sign_out;
  std::string_view notice;
  std::string_view heading;
  std::string_view lede;
  std::string_view band;
  std::string_view start;
  std::string_view empty;
  std::string_view limit_label;
  std::string_view limits_time_label;
  std::string_view limits_memory_label;
  std::string_view limits_reserved_label;
  std::string_view used_memory_label;
  std::string_view reserved_memory_label;
  std::string_view example_label;
  std::string_view sample_input_label;
  std::string_view sample_output_label;
  std::string_view sample_note;
  std::string_view source_label;
  std::string_view submit_label;
  std::string_view submit_hint;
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
  std::string_view try_every_level;
  std::string_view try_every_topic;
  std::string_view clear_filters;
  std::string_view pager_previous;
  std::string_view pager_next;
  std::string_view pager_label;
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
  std::string_view hero_badge;
  std::string_view hero_title;
  std::string_view marquee_label;
  std::string_view prose_lead;
  std::string_view prose_languages;
  std::string_view prose_after_languages;
  std::string_view prose_before_judge;
  std::string_view prose_judge;
  std::string_view prose_tail;
  std::string_view nav_search;
  std::string_view nav_search_label;
  std::string_view level_lede;
  std::string_view level_current_label;
  std::string_view level_submit_label;
};

constexpr Words THAI_WORDS{.curriculum = "หลักสูตร",
                           .tasks = "แบบฝึกหัดทั้งหมด",
                           .settings = "ตั้งค่า",
                           .sign_in = "เข้าสู่ระบบ",
                           .sign_out = "ออกจากระบบ",
                           .notice = "เนื้อหาภาษาไทยและอังกฤษอยู่ในหน้าเดียวกัน",
                           .heading = "หลักสูตร",
                           .lede = "เลือกเส้นทางและเริ่มจากขั้นที่ตรงกับคุณ",
                           .band = "ระดับความยาก",
                           .start = "เริ่มขั้นนี้",
                           .empty = "ยังไม่มีหลักสูตร",
                           .limit_label = "ขีดจำกัด",
                           .limits_time_label = "เวลา",
                           .limits_memory_label = "หน่วยความจำ",
                           .limits_reserved_label = "หน่วยความจำที่จอง",
                           .used_memory_label = "ใช้จริง",
                           .reserved_memory_label = "ที่จองไว้",
                           .example_label = "ตัวอย่าง",
                           .sample_input_label = "ข้อมูลเข้า",
                           .sample_output_label = "ข้อมูลออก",
                           .sample_note = "ไล่ตัวอย่างด้วยมือก่อนเขียนโค้ด",
                           .source_label = "โค้ดของคุณ",
                           .submit_label = "ส่งคำตอบ",
                           .submit_hint = "ส่งโค้ดนี้ ปุ่มยังลอยอยู่แม้เลื่อนหน้า",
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
                           .try_every_level = "ลองทุกระดับ",
                           .try_every_topic = "ลองทุกหัวข้อ",
                           .clear_filters = "ล้างตัวกรองทั้งหมด",
                           .pager_previous = "ก่อนหน้า",
                           .pager_next = "ถัดไป",
                           .pager_label = "การแบ่งหน้า",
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
                           .latest = "ล่าสุด",
                           .hero_badge = "CMS-Learn",
                           .hero_title = "CMS Learn",
                           .marquee_label = "คุณสมบัติหลัก",
                           .prose_lead = "CMS Learn คือแพลตฟอร์มฝึกเขียนโปรแกรมแข่งขันใน",
                           .prose_languages = "ภาษาไทยและอังกฤษ",
                           .prose_after_languages =
                               "สำหรับเดสก์ท็อปและมือถือ ปรับจังหวะการเรียนรู้ได้เองทั้ง",
                           .prose_before_judge = "พร้อม",
                           .prose_judge = "ผลตรวจทันใจ",
                           .prose_tail = "",
                           .nav_search = "ค้นหาโจทย์",
                           .nav_search_label = "ค้นหาโจทย์",
                           .level_lede = "เลือกระดับที่คุณต้องการฝึกบนมาตรวัดความยากเดียวกัน",
                           .level_current_label = "ระดับปัจจุบัน",
                           .level_submit_label = "เลือกระดับนี้"};

constexpr Words ENGLISH_WORDS{.curriculum = "Curriculum",
                              .tasks = "All tasks",
                              .settings = "Settings",
                              .sign_in = "Sign in",
                              .sign_out = "Sign out",
                              .notice = "Thai and English share one page",
                              .heading = "Curriculum",
                              .lede = "Pick a route and start at the stage that fits you",
                              .band = "Difficulty",
                              .start = "Start this stage",
                              .empty = "No curriculum yet",
                              .limit_label = "Limits",
                              .limits_time_label = "Time",
                              .limits_memory_label = "Memory",
                              .limits_reserved_label = "Reserved memory",
                              .used_memory_label = "used",
                              .reserved_memory_label = "reserved",
                              .example_label = "Example",
                              .sample_input_label = "Input",
                              .sample_output_label = "Output",
                              .sample_note = "Trace the example by hand before writing code.",
                              .source_label = "Your code",
                              .submit_label = "Submit",
                              .submit_hint = "Submit this code; the button stays in place while the page scrolls",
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
                              .try_every_level = "Try every level",
                              .try_every_topic = "Try every topic",
                              .clear_filters = "Clear every filter",
                              .pager_previous = "Previous",
                              .pager_next = "Next",
                              .pager_label = "Pages",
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
                              .latest = "Latest",
                              .hero_badge = "CMS-Learn",
                              .hero_title = "CMS Learn",
                              .marquee_label = "Core Features",
                              .prose_lead = "CMS Learn is a competitive programming learning platform in ",
                              .prose_languages = "Thai and English",
                              .prose_after_languages =
                                  " for desktop and mobile. Tailor your own learning pace across the ",
                              .prose_before_judge = " with ",
                              .prose_judge = "instant judging",
                              .prose_tail = ".",
                              .nav_search = "Search tasks",
                              .nav_search_label = "Search tasks",
                              .level_lede =
                                  "Pick the rung you want to work at across the single difficulty scale.",
                              .level_current_label = "Current level",
                              .level_submit_label = "Select level"};

auto lower(std::string_view text) -> std::string {
  auto result = std::string{};
  result.reserve(text.size());
  for (const auto character : text) {
    result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
  }
  return result;
}

/// Every dictionary the shell knows; English is the base, and each other language is an entry here.
const auto WORD_DICTIONARIES = std::map<std::string_view, const Words*, std::less<>>{
    {THAI, &THAI_WORDS},
};

auto words_for(const Locale& locale) -> const Words& {
  const auto found = WORD_DICTIONARIES.find(locale.code);
  return found == WORD_DICTIONARIES.end() ? ENGLISH_WORDS : *found->second;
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
  const auto chosen = [&] {
    if (!requested.empty()) {
      return requested;
    }
    const auto default_tag = lower(default_locale);
    if (std::find(declared.begin(), declared.end(), default_tag) != declared.end()) {
      return default_tag;
    }
    const auto english_tag = std::string{ENGLISH};
    if (std::find(declared.begin(), declared.end(), english_tag) != declared.end()) {
      return english_tag;
    }
    return declared.front();
  }();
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
  const auto other_words = words_for(Locale{.code = locale.other, .other = locale.code});
  data["other_locale_label"] = std::string{other_words.heading};
  data["has_current_locale"] = true;
  data["current_locale_label"] = std::string{words.heading};
  data["locales"] = nlohmann::json::array(
      {{{"code", THAI}, {"label", LOCALE_LABEL_THAI}, {"is_current", locale.code == THAI}},
       {{"code", ENGLISH}, {"label", LOCALE_LABEL_ENGLISH}, {"is_current", locale.code == ENGLISH}}});
  data["site_name"] = std::string{site_name};
  data["site_tagline"] = std::string{site_tagline};
  data["has_tagline"] = !site_tagline.empty();
  data["site_base_url"] = std::string{site_base_url};
  data["has_site_base_url"] = !site_base_url.empty();
  data["contact_email"] = std::string{site_contact_email};
  data["has_contact_email"] = !site_contact_email.empty();
  data["contact_href"] =
      site_contact_email.empty() ? std::string{} : std::string{"mailto:"} + std::string{site_contact_email};
  data["is_signed_in"] = levels.is_learner;
  data["nav"] = {{"curriculum", std::string{words.curriculum}},
                 {"tasks", std::string{words.tasks}},
                 {"settings", std::string{words.settings}},
                 {"level", std::string{words.level}},
                 {"search", std::string{words.nav_search}},
                 {"search_label", std::string{words.nav_search_label}},
                 {"sign_in", std::string{words.sign_in}},
                 {"sign_out", std::string{words.sign_out}}};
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


/// The landing's prose readouts: the words before each, the words in each, and the feature block the
/// engine seeks. The featured words are buttons in the shipped page and plain text in a page whose
/// script never loads, which is why the same model serves both shapes.
struct LandingReadout {
  std::string_view before;
  std::string_view label;
  int feature;
};

/// The feature blocks the marquee carries: badge, title, sentence, and where its buttons lead. The
/// last block carries no button, exactly as the AI-studio source declares it.
struct LandingFeature {
  std::string_view id;
  std::string_view badge;
  std::string_view title;
  std::string_view desc;
  std::vector<std::pair<std::string_view, std::string_view>> buttons;
};

auto landing_readouts(const Locale& locale) -> std::vector<LandingReadout> {
  if (locale.code == THAI) {
    return std::vector<LandingReadout>{
        {"", "สาย USACO", 0},
        {" และ", "สาย IOI", 0},
        {" ค้นหาจาก", "คลังโจทย์", 1},
        {" และสร้างโจทย์ใหม่", "ได้ทันที", 2},
    };
  }
  return std::vector<LandingReadout>{
      {"", "USACO ladder", 0},
      {" and the ", "IOI path", 0},
      {", browse the ", "problem library", 1},
      {", and generate fresh problems ", "on-the-fly", 2},
  };
}

auto landing_features(const Locale& locale) -> std::vector<LandingFeature> {
  if (locale.code == THAI) {
    return std::vector<LandingFeature>{
        {"0", "สายฝึก", "สองสายฝึก",
         "ปรับจังหวะการเรียนรู้ได้เองทั้งสาย USACO และสาย IOI ก้าวหน้าตามจังหวะที่เหมาะกับคุณ",
         {{"USACO", "/curriculum#t-usaco"}, {"IOI", "/curriculum#t-ioi"}}},
        {"1", "คลังโจทย์", "คลังโจทย์",
         "เลือกฝึกจากคลังโจทย์ร่วมกันครบทุกหัวข้อและระดับความยาก ทั้งภาษาไทยและอังกฤษ",
         {{"เลือกดูโจทย์", "/tasks"}}},
        {"2", "สร้างทันที", "สร้างทันที",
         "สร้างโจทย์ฝึกซ้อมใหม่ได้ตลอดเวลาเมื่อต้องการโจทย์เพิ่ม พร้อมตรวจสอบก่อนเผยแพร่",
         {{"สร้างโจทย์", "/tasks"}}},
        {"3", "ตรวจผล", "ตรวจผลไว",
         "ส่งโค้ดได้ทุกเวลาทั้งเดสก์ท็อปและมือถือ พร้อมผลการตรวจที่เที่ยงตรงในทุกครั้ง", {}},
    };
  }
  return std::vector<LandingFeature>{
      {"0", "TRACKS", "Two Tracks",
       "Tailor your own learning pace across the USACO ladder and the IOI path as you progress.",
       {{"USACO", "/curriculum#t-usaco"}, {"IOI", "/curriculum#t-ioi"}}},
      {"1", "LIBRARY", "Task Bank",
       "Browse one shared problem library across topics and difficulty levels in Thai and English.",
       {{"Browse Tasks", "/tasks"}}},
      {"2", "ON-THE-FLY", "On-the-Fly",
       "Generate fresh practice problems whenever you want more drills, verified before release.",
       {{"Generate Tasks", "/tasks"}}},
      {"3", "JUDGE", "Fast Judge",
       "Run solutions anytime on desktop or mobile with reliable judging for every submission.", {}},
  };
}

/// The curriculum map the root used to lead with; it moved to `/curriculum` (ADR 0079 as amended) and
/// renders from the same model the root always built, plus the address the header's link carries.
auto curriculum_model(const Locale& locale, const std::vector<bank::Track>& tracks,
                      std::string_view site_name, const LevelView& levels) -> nlohmann::json {
  auto data = home_model(locale, tracks, site_name, levels);
  data["curriculum_href"] = "/curriculum";
  return data;
}

/// Builds the model `home.html` renders: the landing at the root, per the AI-studio source.
auto landing_model(const Locale& locale, std::string_view site_name, const LevelView& levels)
    -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = shell_model(locale, site_name, levels);
  data["hero_badge"] = std::string{words.hero_badge};
  data["hero_title"] = std::string{words.hero_title};
  data["marquee_label"] = std::string{words.marquee_label};
  data["prose_lead"] = std::string{words.prose_lead};
  data["prose_languages"] = std::string{words.prose_languages};
  data["prose_after_languages"] = std::string{words.prose_after_languages};
  data["prose_before_judge"] = std::string{words.prose_before_judge};
  data["prose_judge"] = std::string{words.prose_judge};
  data["prose_tail"] = std::string{words.prose_tail};
  data["judge_feature"] = 3;

  data["prose_readouts"] = nlohmann::json::array();
  for (const auto& readout : landing_readouts(locale)) {
    data["prose_readouts"].push_back({{"id", "r" + std::to_string(readout.feature)},
                                      {"before", std::string{readout.before}},
                                      {"label", std::string{readout.label}},
                                      {"feature", readout.feature}});
  }

  data["landing_features"] = nlohmann::json::array();
  for (const auto& feature : landing_features(locale)) {
    auto buttons = nlohmann::json::array();
    for (const auto& [label_text, href] : feature.buttons) {
      buttons.push_back({{"label", std::string{label_text}}, {"href", std::string{href}}});
    }
    data["landing_features"].push_back({{"id", std::string{feature.id}},
                                        {"block", std::string{feature.id}},
                                        {"badge", std::string{feature.badge}},
                                        {"title", std::string{feature.title}},
                                        {"desc", std::string{feature.desc}},
                                        {"buttons", std::move(buttons)},
                                        {"has_buttons", !feature.buttons.empty()}});
  }
  return data;
}

auto level_model(const Locale& locale, std::string_view site_name, const LevelView& levels,
                 std::string_view site_tagline, std::string_view site_base_url,
                 std::string_view site_contact_email) -> nlohmann::json {
  const auto& words = words_for(locale);
  auto data = with_canonical(
      shell_model(locale, site_name, levels, site_tagline, site_base_url, site_contact_email),
      site_base_url, "/level");
  data["heading"] = std::string{words.level};
  data["lede"] = std::string{words.level_lede};
  data["current_label"] = std::string{words.level_current_label};
  data["submit_label"] = std::string{words.level_submit_label};
  data["band_label"] = std::string{words.band};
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
  data["submit_hint"] = std::string{words.submit_hint};
  data["verdict_pending"] = std::string{words.verdict_pending};
  data["submit_action"] = "/tasks/" + task.id + "/submit";
  data["verdict_stream_url"] = "/tasks/" + task.id + "/verdict/stream";
  data["task"] = {{"title", label(locale, task.title_en, {{"th", task.title_th}})},
                  {"limit_label", std::string{words.limit_label}},
                  {"limits_time_label", std::string{words.limits_time_label}},
                  {"limits_memory_label", std::string{words.limits_memory_label}},
                  {"limits_reserved_label", std::string{words.limits_reserved_label}},
                  {"time_ms", task.time_limit_ms},
                  {"used_memory_label", std::string{words.used_memory_label}},
                  {"memory_used_mb", task.memory_used_limit_mb},
                  {"reserved_memory_label", std::string{words.reserved_memory_label}},
                  {"memory_reserved_mb", task.memory_reserved_limit_mb},
                  {"sample_input_label", std::string{words.sample_input_label}},
                  {"sample_output_label", std::string{words.sample_output_label}},
                  {"sample_note", std::string{words.sample_note}},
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
    const auto is_chosen =
        std::find(page.topics.begin(), page.topics.end(), topic.id) != page.topics.end();
    auto without = std::string{"/tasks?"};
    auto query = std::string{};
    for (const auto& other : page.topics) {
      if (other == topic.id) {
        continue;
      }
      if (!query.empty()) {
        query += "&";
      }
      query += "topic:" + other + "=on";
    }
    if (page.level_min != 0) {
      if (!query.empty()) {
        query += "&";
      }
      query += "level=" + std::to_string(page.level_min) + "-" + std::to_string(page.level_max);
    }
    without += query;
    listed.push_back({{"id", topic.id},
                      {"label", topic_label},
                      {"is_chosen", is_chosen},
                      {"href", without}});
    if (is_chosen) {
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
  data["chosen_topics"] = nlohmann::json::array();
  for (const auto& topic : data["topics"]) {
    if (topic["is_chosen"] == true) {
      data["chosen_topics"].push_back(topic);
    }
  }
  data["unchosen_topics"] = nlohmann::json::array();
  for (const auto& topic : data["topics"]) {
    if (topic["is_chosen"] == false) {
      data["unchosen_topics"].push_back(topic);
    }
  }
  data["topics_line"] = chosen.empty() ? std::string{words.all_topics} : chosen;
  data["solved_label"] = std::string{words.solved};
  data["attempted_label"] = std::string{words.attempted};
  data["has_tasks"] = !page.tasks.empty();

  auto suggestions = nlohmann::json::array();
  const auto is_filtered = page.level_min != 0 || !page.topics.empty();
  if (is_filtered) {
    auto topics_query = std::string{};
    for (const auto& topic_id : page.topics) {
      if (!topics_query.empty()) {
        topics_query += "&";
      }
      topics_query += "topic:" + topic_id + "=on";
    }
    if (!page.topics.empty()) {
      suggestions.push_back({{"id", "drop-level"},
                             {"label", std::string{words.try_every_level}},
                             {"href", "/tasks?" + topics_query}});
    }
    if (page.level_min != 0) {
      suggestions.push_back(
          {{"id", "drop-topics"},
           {"label", std::string{words.try_every_topic}},
           {"href", "/tasks?level=" + std::to_string(page.level_min) + "-" +
                        std::to_string(page.level_max)}});
    }
    suggestions.push_back(
        {{"id", "drop-all"}, {"label", std::string{words.clear_filters}}, {"href", "/tasks"}});
  }
  data["has_suggestions"] = !suggestions.empty();
  data["empty_suggestions"] = std::move(suggestions);

  const auto page_count = page.total == 0
                              ? std::int64_t{1}
                              : (page.total + page.page_size - 1) / page.page_size;
  auto base_query = std::string{};
  for (const auto& topic_id : page.topics) {
    if (!base_query.empty()) {
      base_query += "&";
    }
    base_query += "topic:" + topic_id + "=on";
  }
  if (page.level_min != 0) {
    if (!base_query.empty()) {
      base_query += "&";
    }
    base_query += "level=" + std::to_string(page.level_min) + "-" + std::to_string(page.level_max);
  }
  const auto page_href = [&base_query](std::int64_t number) {
    auto query = base_query;
    if (!query.empty()) {
      query += "&";
    }
    query += "page=" + std::to_string(number);
    return "/tasks?" + query;
  };
  data["has_pager"] = page_count > 1;
  data["pager_pages"] = nlohmann::json::array();
  for (auto number = std::int64_t{1}; number <= page_count; ++number) {
    data["pager_pages"].push_back({{"id", std::to_string(number)},
                                   {"label", std::to_string(number)},
                                   {"href", page_href(number)},
                                   {"is_current", number == page.page}});
  }
  data["pager_previous_label"] = std::string{words.pager_previous};
  data["pager_next_label"] = std::string{words.pager_next};
  data["pager_label"] = std::string{words.pager_label};
  data["pager_previous_href"] = page_href(std::max<std::int64_t>(1, page.page - 1));
  data["pager_next_href"] = page_href(std::min<std::int64_t>(page_count, page.page + 1));
  data["tasks"] = nlohmann::json::array();
  for (const auto& task : page.tasks) {
    auto squares = nlohmann::json::array();
    const auto filled = difficulty_squares(task.difficulty);
    for (auto index = 0; index < DIFFICULTY_SQUARE_COUNT; ++index) {
      squares.push_back({{"id", std::to_string(index)}, {"is_filled", index < filled}});
    }
    auto tags = nlohmann::json::array();
    for (const auto& id : task.topics) {
      for (const auto& topic : vocabulary) {
        if (topic.id == id) {
          tags.push_back(
              {{"id", topic.id}, {"label", label(locale, topic.label_en, {{"th", topic.label_th}})}});
          break;
        }
      }
    }
    const auto mark = page.marks.find(task.id);
    data["tasks"].push_back({{"id", task.id},
                             {"title", label(locale, task.title_en, {{"th", task.title_th}})},
                             {"difficulty", task.difficulty},
                             {"difficulty_squares", std::move(squares)},
                             {"topics", std::move(tags)},
                             {"is_attempted", mark != page.marks.end() && mark->second.is_attempted},
                             {"is_solved", mark != page.marks.end() && mark->second.is_solved}});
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
