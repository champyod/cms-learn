#include <cms/api/settings_page.hpp>

#include <cms/api/settings_catalogue.hpp>
#include <cms/settings_defaults.hpp>
#include <cms/settings_read.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cms::api {
namespace {

constexpr std::string_view SECRET_TIER = "secret";
/// What a stored secret renders as: the page says it is there and that it is sealed, never what it holds.
constexpr std::string_view SEALED_MARK = "sealed";
/// The marker the visible settings carry instead of a secret's value (settings_view.cpp). The page never sees the seal
/// itself: a secret is redacted before the route reads it, which is why the marker is what tells this page that a value
/// exists at all.
constexpr std::string_view REDACTED_MARK = "<redacted>";

/// The one public sentence the policy page and the signup notice render, so they cannot say different things.
constexpr std::string_view RETENTION_NOTICE_KEY = "site.retention_notice";

struct SettingsWords {
  std::string_view title;
  std::string_view lede;
  std::string_view submit_label;
  std::string_view secret_hint;
};

constexpr SettingsWords THAI_SETTINGS{.title = "ตั้งค่า",
                                      .lede = "ค่าที่ระบบอ่านจริง แต่ละรายการมีชั้นการเข้าถึงกำกับ",
                                      .submit_label = "บันทึก",
                                      .secret_hint = "เก็บไว้แบบ sealed แล้ว ปล่อยว่างไว้เพื่อใช้ค่าเดิม"};

constexpr SettingsWords ENGLISH_SETTINGS{.title = "Settings",
                                         .lede = "The values the system reads, each with its access tier.",
                                         .submit_label = "Save",
                                         .secret_hint = "Stored sealed; leave it empty to keep the current value"};

/// The group tabs name the domain a reader is about to edit, not its catalogue prefix. A group this table
/// does not know falls back to the prefix itself, so a new catalogue domain is never a blank tab.
struct GroupWords {
  std::string_view key;
  std::string_view english;
  std::string_view thai;
};

constexpr GroupWords GROUP_WORDS[]{
    {"site", "Site", "ไซต์และการลงทะเบียน"},
    {"identity", "Identity", "ตัวตนและการเข้าสู่ระบบ"},
    {"mail", "Mail", "ไปรษณีย์"},
};

/// The field labels name what the value does, in the reader's language; the key stays beside it, because
/// the key is what the form posts and what the CLI and plan use. These cover the implemented list in
/// `settings_catalogue.hpp`; a key outside the table labels itself, the way the page labelled all of them
/// before the words existed.
struct SettingLabel {
  std::string_view key;
  std::string_view english;
  std::string_view thai;
};

constexpr SettingLabel SETTING_LABEL_WORDS[]{
    {"site.name", "Site name", "ชื่อไซต์"},
    {"site.registration_open", "Registration open", "เปิดรับสมัคร"},
    {"site.registration_domain_allowlist", "Registration domain allowlist", "โดเมนที่อนุญาตให้สมัคร"},
    {"site.registration_requires_approval", "Registration requires approval", "การสมัครต้องได้รับอนุมัติ"},
    {"site.registration_requires_email", "Registration requires e-mail", "การสมัครต้องยืนยันอีเมล"},
    {"identity.session_absolute_hours", "Absolute session lifetime (hours)", "อายุเซสชันสูงสุด (ชั่วโมง)"},
    {"identity.password_min_length", "Minimum password length", "ความยาวรหัสผ่านขั้นต่ำ"},
    {"identity.elevation_minutes", "Elevation window (minutes)", "หน้าต่างการยกระดับสิทธิ์ (นาที)"},
    {"identity.argon2_memory_kib", "Argon2 memory cost (KiB)", "หน่วยความจำของ Argon2 (KiB)"},
    {"identity.argon2_iterations", "Argon2 iterations", "รอบการทำซ้ำของ Argon2"},
    {"mail.enabled", "Mail enabled", "เปิดใช้การส่งอีเมล"},
    {"mail.host", "SMTP host", "โฮสต์ SMTP"},
    {"mail.port", "SMTP port", "พอร์ต SMTP"},
    {"mail.username", "SMTP username", "ชื่อผู้ใช้ SMTP"},
    {"mail.password", "SMTP password", "รหัสผ่าน SMTP"},
    {"mail.from_address", "From address", "ที่อยู่ผู้ส่ง"},
    {"mail.starttls", "Require STARTTLS", "บังคับใช้ STARTTLS"},
};

auto setting_label(const Locale& locale, std::string_view key) -> std::string {
  const auto found =
      std::find_if(std::begin(SETTING_LABEL_WORDS), std::end(SETTING_LABEL_WORDS),
                   [key](const SettingLabel& entry) { return entry.key == key; });
  if (found == std::end(SETTING_LABEL_WORDS)) {
    return std::string{key};
  }
  return label(locale, found->english, found->thai);
}

auto group_label(const Locale& locale, std::string_view group) -> std::string {
  const auto found = std::find_if(std::begin(GROUP_WORDS), std::end(GROUP_WORDS),
                                  [group](const GroupWords& entry) { return entry.key == group; });
  if (found == std::end(GROUP_WORDS)) {
    return std::string{group};
  }
  return label(locale, found->english, found->thai);
}

/// What a change costs, in the reader's language, matching the words the design preview derives from
/// `strings.ts`: one source sentence per reload class, spoken in the locale the page renders.
auto setting_effect_label(const Locale& locale, std::string_view reload) -> std::string {
  if (reload == "hot") {
    return label(locale, "takes effect immediately", "มีผลทันที");
  }
  return label(locale,
               "takes effect after the api service restarts; the running service keeps the old value "
               "until then",
               "มีผลหลังบริการ api รีสตาร์ท; บริการที่กำลังรันยังใช้ค่าเดิมจนกว่านั้น");
}

auto group_of(std::string_view key) -> std::string {
  const auto separator = key.find('.');
  return std::string{key.substr(0, separator)};
}

auto pick(const Locale& locale, std::string_view english, std::string_view thai) -> std::string {
  return label(locale, english, {{"th", thai}});
}

}  // namespace

auto site_name_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.name");
}

auto site_tagline_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.tagline");
}

auto site_base_url_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.base_url");
}

auto site_contact_email_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.contact_email");
}

auto site_locale_default_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.locale_default");
}

auto site_locales_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, "site.locales");
}

auto retention_notice_of(const SettingsStore& store) -> std::string {
  const auto settings = store.load();
  const auto snapshot =
      settings == nullptr ? std::make_shared<const SettingsSnapshot>() : settings;
  return cms::setting_text(*snapshot, RETENTION_NOTICE_KEY);
}

auto settings_model(const Locale& locale, std::string_view site_name,
                    const std::vector<VisibleSetting>& settings, std::string_view requested_group,
                    std::string_view site_tagline, std::string_view site_base_url,
                    std::string_view site_contact_email) -> nlohmann::json {
  auto groups = std::vector<std::string>{};
  for (const auto& setting : settings) {
    if (!is_implemented(setting.key)) {
      continue;
    }
    const auto group = setting_scope(setting.key);
    if (std::find(groups.begin(), groups.end(), group) == groups.end()) {
      groups.push_back(group);
    }
  }
  const auto requested = std::string{requested_group};
  const auto active = std::find(groups.begin(), groups.end(), requested) != groups.end()
                          ? requested
                          : (groups.empty() ? std::string{} : groups.front());

  auto data = shell_model(locale, site_name, LevelView{}, site_tagline, site_base_url,
                          site_contact_email);
  data["is_signed_in"] = true;
  data["canonical_href"] = site_base_url.empty() ? std::string{}
                                                 : std::string{site_base_url} + "/settings";
  data["has_canonical"] = !site_base_url.empty();
  data["title"] = pick(locale, ENGLISH_SETTINGS.title, THAI_SETTINGS.title);
  data["lede"] = pick(locale, ENGLISH_SETTINGS.lede, THAI_SETTINGS.lede);
  data["submit_label"] = pick(locale, ENGLISH_SETTINGS.submit_label, THAI_SETTINGS.submit_label);
  data["secret_hint"] = secret_hint_label(locale);
  data["action"] = "/settings";
  data["active_group"] = active;

  data["groups"] = nlohmann::json::array();
  for (const auto& group : groups) {
    data["groups"].push_back({{"key", group}, {"label", group_label(locale, group)}});
  }

  // Only a setting a service reads is offered (ADR 0054 §5): the catalogue lists 113 keys and the platform reads 25 of them, and a
  // field whose edit changes nothing is a promise the platform cannot keep. The unread ones are recorded in the record, not
  // shown with a warning: a warning still offers them.
  auto offered = std::vector<VisibleSetting>{};
  for (const auto& setting : settings) {
    if (is_implemented(setting.key)) {
      offered.push_back(setting);
    }
  }

  data["counts"] = {{"catalogued", static_cast<int>(settings.size())},
                    {"offered", static_cast<int>(offered.size())}};
  data["unread_note"] = pick(locale,
                             "Only the settings the system reads are offered. The rest are catalogued and unread, and are "
                             "recorded rather than shown.",
                             "แสดงเฉพาะค่าที่ระบบอ่านจริง ค่าที่เหลืออยู่ในสารบัญแต่ยังไม่มีใครอ่าน จึงบันทึกไว้แทนการแสดง");
  data["settings"] = nlohmann::json::array();
  for (const auto& setting : offered) {
    if (setting_scope(setting.key) != active) {
      continue;
    }
    data["settings"].push_back(setting_field(setting, locale));
  }
  return data;
}

auto setting_field(const VisibleSetting& setting, const Locale& locale) -> nlohmann::json {
  const auto is_secret = setting.tier == SECRET_TIER;
  // A secret is write-only on a page: it shows that a value is stored and that it is sealed, and the value itself never
  // leaves the row (ADR 0054 §4).
  const auto shown = is_secret
                         ? (setting.value == REDACTED_MARK ? std::string{SEALED_MARK} : std::string{})
                         : setting.value;
  return {{"key", setting.key},
          {"tier", setting.tier},
          {"description", setting_label(locale, setting.key)},
          {"value", shown},
          {"scope", setting_scope(setting.key)},
          {"permission", setting_permission(setting.tier)},
          {"effect", setting_effect_label(locale, setting.reload)},
          {"sealed", is_secret}};
}

auto secret_hint_label(const Locale& locale) -> std::string {
  return pick(locale, ENGLISH_SETTINGS.secret_hint, THAI_SETTINGS.secret_hint);
}

}  // namespace cms::api
