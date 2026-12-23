#include <cms/api/settings_write.hpp>

#include <cms/approval_mode.hpp>
#include <cms/seal.hpp>
#include <cms/settings_defaults.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <sqlpp23/sqlpp23.h>

#include <cms/api/uuid.hpp>

#include <cms/db/tables.hpp>

namespace cms::api {

namespace {

constexpr std::string_view SECRET_TIER = "secret";
constexpr std::string_view SITE_NAME_KEY = "site.name";
constexpr std::string_view SITE_TAGLINE_KEY = "site.tagline";
constexpr std::string_view SITE_BASE_URL_KEY = "site.base_url";
constexpr std::size_t SITE_BASE_URL_MAX_BYTES = 255;
constexpr std::string_view SITE_CONTACT_EMAIL_KEY = "site.contact_email";
constexpr std::string_view SITE_LOCALES_KEY = "site.locales";
constexpr std::string_view SITE_LOCALE_DEFAULT_KEY = "site.locale_default";
constexpr std::string_view SITE_TIMEZONE_KEY = "site.timezone";
constexpr std::string_view SITE_MAINTENANCE_MESSAGE_KEY = "site.maintenance_message";
constexpr std::size_t MAINTENANCE_MESSAGE_MAX_CODE_POINTS = 500;
constexpr std::string_view ZONEINFO_ROOT = "/usr/share/zoneinfo";
constexpr std::size_t SITE_TIMEZONE_MAX_BYTES = 64;
constexpr std::size_t SITE_LOCALES_MAX_BYTES = 255;
constexpr std::size_t EMAIL_MAX_BYTES = 254;
constexpr std::size_t EMAIL_LOCAL_MAX_BYTES = 64;
constexpr std::size_t EMAIL_LABEL_MAX_CHARS = 63;
constexpr std::size_t EMAIL_DOMAIN_MAX_BYTES = 253;

/// One code point of UTF-8, or nothing when the bytes are not the encoding RFC 3629 defines: a continuation
/// byte out of place, an overlong form, a surrogate, or a sequence cut short at the end.
struct Decoded {
  std::uint32_t point{};
  std::size_t width{};
};

auto decode_utf8(std::string_view text, std::size_t at) -> std::optional<Decoded> {
  const auto lead = static_cast<unsigned char>(text[at]);
  if (lead < 0x80U) {
    return Decoded{.point = lead, .width = 1};
  }
  auto width = std::size_t{0};
  auto point = std::uint32_t{0};
  auto lowest = std::uint32_t{0};
  if (lead >= 0xC2U && lead <= 0xDFU) {
    width = 2;
    point = lead & 0x1FU;
    lowest = 0x80U;
  } else if (lead >= 0xE0U && lead <= 0xEFU) {
    width = 3;
    point = lead & 0x0FU;
    lowest = 0x800U;
  } else if (lead >= 0xF0U && lead <= 0xF4U) {
    width = 4;
    point = lead & 0x07U;
    lowest = 0x10000U;
  } else {
    return std::nullopt;
  }
  if (at + width > text.size()) {
    return std::nullopt;
  }
  for (auto offset = std::size_t{1}; offset < width; ++offset) {
    const auto next = static_cast<unsigned char>(text[at + offset]);
    if ((next & 0xC0U) != 0x80U) {
      return std::nullopt;
    }
    point = (point << 6U) | (next & 0x3FU);
  }
  if (point < lowest || point > 0x10FFFFU || (point >= 0xD800U && point <= 0xDFFFU)) {
    return std::nullopt;
  }
  return Decoded{.point = point, .width = width};
}

/// C0 (U+0000-U+001F), U+007F and C1 (U+0080-U+009F): characters that break what a value is printed into —
/// an HTML title or header, a mail header — rather than showing as part of the name.
auto is_control(std::uint32_t point) -> bool {
  return point <= 0x1FU || (point >= 0x7FU && point <= 0x9FU);
}

enum class TextRule : std::uint8_t { accepted, not_utf8, control_character, too_long };

/// The first reason @p value fails the text rule for a rendered site value of @p max_points code points, so the
/// refusal can say which of the three rules broke: the caller names the key and the reason rather than echoing
/// a silent boolean.
auto check_text_value(std::string_view value, std::size_t max_points) -> TextRule {
  auto points = std::size_t{0};
  for (auto at = std::size_t{0}; at < value.size();) {
    const auto decoded = decode_utf8(value, at);
    if (!decoded) {
      return TextRule::not_utf8;
    }
    if (is_control(decoded->point)) {
      return TextRule::control_character;
    }
    if (points >= max_points) {
      return TextRule::too_long;
    }
    at += decoded->width;
    ++points;
  }
  return TextRule::accepted;
}

/// A bare http:// or https:// origin: a non-empty host of ASCII letters, digits, '.' or '-', an optional
/// :port of 1..65535 digits, and nothing after it — no path, query, fragment, userinfo or whitespace.
auto is_origin_url(std::string_view value) -> bool {
  auto rest = std::string_view{};
  if (value.starts_with("https://")) {
    rest = value.substr(8);
  } else if (value.starts_with("http://")) {
    rest = value.substr(7);
  } else {
    return false;
  }
  auto host = std::size_t{0};
  while (host < rest.size() &&
         (std::isalpha(static_cast<unsigned char>(rest[host])) != 0 ||
          std::isdigit(static_cast<unsigned char>(rest[host])) != 0 || rest[host] == '.' ||
          rest[host] == '-')) {
    ++host;
  }
  if (host == 0 || !std::isalnum(static_cast<unsigned char>(rest.front())) ||
      !std::isalnum(static_cast<unsigned char>(rest[host - 1]))) {
    return false;
  }
  for (auto index = std::size_t{1}; index < host; ++index) {
    if (rest[index] == '.' && rest[index - 1] == '.') {
      return false;
    }
  }
  if (host == rest.size()) {
    return true;
  }
  if (rest[host] != ':') {
    return false;
  }
  const auto port = rest.substr(host + 1);
  if (port.empty() || port.size() > 5) {
    return false;
  }
  auto number = std::uint32_t{0};
  for (const auto digit : port) {
    if (std::isdigit(static_cast<unsigned char>(digit)) == 0) {
      return false;
    }
    number = number * 10U + static_cast<std::uint32_t>(digit - '0');
  }
  return number >= 1U && number <= 65535U;
}

/// One label of an email domain: ASCII letters, digits, '.' and '-', 1..63 characters, the first and last
/// alphanumeric, and no two dots in a row.
auto is_email_domain(std::string_view domain) -> bool {
  if (domain.empty() || domain.size() > EMAIL_DOMAIN_MAX_BYTES) {
    return false;
  }
  auto label_length = std::size_t{0};
  for (auto index = std::size_t{0}; index < domain.size(); ++index) {
    const auto character = domain[index];
    const auto byte = static_cast<unsigned char>(character);
    if (character == '.') {
      if (label_length == 0 ||
          std::isalnum(static_cast<unsigned char>(domain[index - 1])) == 0) {
        return false;
      }
      label_length = 0;
      continue;
    }
    if (std::isalpha(byte) == 0 && std::isdigit(byte) == 0 && character != '-') {
      return false;
    }
    ++label_length;
    if (label_length > EMAIL_LABEL_MAX_CHARS) {
      return false;
    }
  }
  return label_length > 0 && std::isalnum(static_cast<unsigned char>(domain.back())) != 0;
}

/// A single bare address local@domain: an ASCII local part of letters, digits, '.', '_', '%', '+', '-',
/// 1..64 bytes, not starting or ending with '.', no '..'; a domain of dot-separated labels over letters,
/// digits, '-' and '.', each 1..63 characters, starting and ending alphanumeric; and at most 254 bytes
/// in total. Whitespace, control characters, mail-header and mailto delimiters and non-ASCII bytes fail
/// the alphabet check.
auto is_bare_email(std::string_view value) -> bool {
  if (value.size() > EMAIL_MAX_BYTES) {
    return false;
  }
  const auto at = value.find('@');
  if (at == std::string_view::npos || value.find('@', at + 1) != std::string_view::npos) {
    return false;
  }
  const auto local = value.substr(0, at);
  const auto domain = value.substr(at + 1);
  if (local.empty() || local.size() > EMAIL_LOCAL_MAX_BYTES || local.front() == '.' ||
      local.back() == '.') {
    return false;
  }
  for (auto index = std::size_t{0}; index < local.size(); ++index) {
    const auto character = local[index];
    const auto byte = static_cast<unsigned char>(character);
    if (std::isalpha(byte) == 0 && std::isdigit(byte) == 0 && character != '.' && character != '_' &&
        character != '%' && character != '+' && character != '-') {
      return false;
    }
    if (character == '.' && index > 0 && local[index - 1] == '.') {
      return false;
    }
  }
  return is_email_domain(domain);
}

/// One locale tag: two or three lowercase ASCII letters, then any number of '-' groups of two to eight
/// lowercase letters or digits (the BCP-47 shape the declared site.locales list uses).
auto is_locale_tag(std::string_view tag) -> bool {
  const auto is_lower_letter = [](char character) {
    return character >= 'a' && character <= 'z';
  };
  const auto is_lower_alphanumeric = [is_lower_letter](char character) {
    return is_lower_letter(character) || (character >= '0' && character <= '9');
  };
  if (tag.size() < 2 || tag.size() > 64) {
    return false;
  }
  auto at = std::size_t{0};
  while (at < tag.size() && is_lower_letter(tag[at])) {
    ++at;
  }
  if (at < 2 || at > 3) {
    return false;
  }
  if (at == tag.size()) {
    return true;
  }
  while (at < tag.size()) {
    if (tag[at] != '-') {
      return false;
    }
    const auto group_start = at + 1;
    auto group_end = group_start;
    while (group_end < tag.size() && group_end - group_start < 8 &&
           is_lower_alphanumeric(tag[group_end])) {
      ++group_end;
    }
    if (group_end - group_start < 2) {
      return false;
    }
    at = group_end;
  }
  return true;
}

/// Splits a site.locales list on ',', trimming spaces and tabs around each entry. A list is refused
/// when it is empty, longer than the cap, has an empty entry, carries a tag outside the grammar, repeats
/// a tag, or omits "en" — the base language. Returns the first refusal naming site.locales and the reason,
/// or empty and fills @p tags.
auto parse_locales(std::string_view value, std::vector<std::string_view>& tags) -> std::string {
  tags.clear();
  const auto name = std::string{SITE_LOCALES_KEY};
  if (value.empty()) {
    return name + " must list at least one locale tag";
  }
  if (value.size() > SITE_LOCALES_MAX_BYTES) {
    return name + " is longer than " + std::to_string(SITE_LOCALES_MAX_BYTES) + " characters";
  }
  auto start = std::size_t{0};
  while (true) {
    const auto comma = value.find(',', start);
    const auto entry = value.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                           : comma - start);
    const auto begin = entry.find_first_not_of(" \t");
    if (begin == std::string_view::npos) {
      return name + " must not contain an empty entry";
    }
    const auto end = entry.find_last_not_of(" \t");
    const auto tag = entry.substr(begin, end - begin + 1);
    if (!is_locale_tag(tag)) {
      return name + " has an invalid locale tag";
    }
    if (std::ranges::find(tags, tag) != tags.end()) {
      return name + " must not repeat a locale tag";
    }
    tags.push_back(tag);
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  if (std::ranges::find(tags, std::string_view{"en"}) == tags.end()) {
    return name + " must include en";
  }
  return {};
}

auto locale_tag_refusal(std::string_view value) -> std::string {
  if (!is_locale_tag(value)) {
    return std::string{SITE_LOCALE_DEFAULT_KEY} + " must be one locale tag";
  }
  return {};
}

auto is_inside(const std::filesystem::path& root, const std::filesystem::path& candidate) -> bool {
  if (candidate == root) {
    return false;
  }
  auto root_part = root.begin();
  auto candidate_part = candidate.begin();
  for (; root_part != root.end(); ++root_part, ++candidate_part) {
    if (candidate_part == candidate.end() || *candidate_part != *root_part) {
      return false;
    }
  }
  return candidate_part != candidate.end();
}

/// Whether @p value is one name in the system IANA time-zone database: non-empty, at most 64 bytes, not
/// starting with '/', no '..' path component, no backslash, no control character or whitespace, and the
/// path below `/usr/share/zoneinfo` resolving to a regular file that stays inside the root once symlinks
/// are followed.
auto is_iana_time_zone(std::string_view value) -> bool {
  if (value.empty() || value.size() > SITE_TIMEZONE_MAX_BYTES || value.front() == '/') {
    return false;
  }
  if (value.find('\\') != std::string_view::npos) {
    return false;
  }
  for (const auto character : value) {
    if (is_control(static_cast<unsigned char>(character)) ||
        std::isspace(static_cast<unsigned char>(character)) != 0) {
      return false;
    }
  }
  for (auto at = std::size_t{0}; at <= value.size();) {
    const auto slash = value.find('/', at);
    const auto end = slash == std::string_view::npos ? value.size() : slash;
    if (value.substr(at, end - at) == "..") {
      return false;
    }
    at = end + 1;
  }
  auto error = std::error_code{};
  const auto root = std::filesystem::weakly_canonical(std::filesystem::path{ZONEINFO_ROOT}, error);
  if (error) {
    return false;
  }
  const auto candidate =
      std::filesystem::weakly_canonical(root / std::filesystem::path{value}, error);
  if (error || !is_inside(root, candidate)) {
    return false;
  }
  return std::filesystem::is_regular_file(candidate, error) && !error;
}

auto timezone_refusal(std::string_view value) -> std::string {
  const auto name = std::string{SITE_TIMEZONE_KEY};
  if (value.empty()) {
    return name + " must not be empty";
  }
  if (value.size() > SITE_TIMEZONE_MAX_BYTES) {
    return name + " is longer than " + std::to_string(SITE_TIMEZONE_MAX_BYTES) + " bytes";
  }
  if (!is_iana_time_zone(value)) {
    return name + " is not a known IANA time zone";
  }
  return {};
}

auto is_integer(std::string_view text) -> bool {
  if (text.empty()) {
    return false;
  }
  const auto start = text.front() == '-' ? std::string_view{text}.substr(1) : text;
  return !start.empty() &&
         std::ranges::all_of(start, [](char character) {
           return std::isdigit(static_cast<unsigned char>(character)) != 0;
         });
}

auto entry_for(const std::vector<CatalogueEntry>& catalogue, std::string_view key)
    -> const CatalogueEntry* {
  const auto found = std::ranges::find(catalogue, key, &CatalogueEntry::key);
  return found == catalogue.end() ? nullptr : &*found;
}

/// A 36-character UUID, checked before the value is placed in a `SET LOCAL` statement: a session variable
/// cannot be bound as a parameter, so the shape is the guard that makes the literal safe.
auto setting_exists(db::connection& database, std::string_view key) -> bool {
  for (const auto& row :
       database(sqlpp::select(db::settings.key)
                    .from(db::settings)
                    .where(db::settings.key == std::string{key}))) {
    (void)row;
    return true;
  }
  return false;
}

auto store(db::connection& database, const CatalogueEntry& entry, std::string_view value,
           const Actor& actor) -> void {
  if (setting_exists(database, entry.key)) {
    database(sqlpp::update(db::settings)
                 .set(db::settings.valueText = std::string{value},
                      db::settings.kind = entry.kind, db::settings.tier = entry.tier,
                      db::settings.updatedAt = db::now_stamp(),
                      db::settings.actorKind = actor.kind,
                      db::settings.learnerActorId = actor_id_of(actor, ACTOR_KIND_LEARNER),
                      db::settings.adminActorId = actor_id_of(actor, ACTOR_KIND_ADMIN),
                      db::settings.systemActorId = actor_id_of(actor, ACTOR_KIND_SYSTEM))
                 .where(db::settings.key == entry.key));
    return;
  }
  database(sqlpp::insert_into(db::settings).set(
      db::settings.key = entry.key, db::settings.kind = entry.kind,
      db::settings.valueText = std::string{value}, db::settings.tier = entry.tier,
      db::settings.actorKind = actor.kind,
      db::settings.learnerActorId = actor_id_of(actor, ACTOR_KIND_LEARNER),
      db::settings.adminActorId = actor_id_of(actor, ACTOR_KIND_ADMIN),
      db::settings.systemActorId = actor_id_of(actor, ACTOR_KIND_SYSTEM)));
}

}  // namespace

auto matches_kind(std::string_view kind, std::string_view value) -> bool {
  if (kind == "bool") {
    return value == "true" || value == "false";
  }
  if (kind == "int") {
    return is_integer(value);
  }
  return kind == "text";
}

auto key_refusal(std::string_view key, std::string_view value) -> std::string {
  if (key == "tasks.approval_mode") {
    if (std::ranges::any_of(cms::k_approval_modes, [value](std::string_view mode) { return mode == value; })) {
      return {};
    }
    auto accepted = std::string{};
    for (const auto mode : cms::k_approval_modes) {
      accepted += accepted.empty() ? "" : ", ";
      accepted += mode;
    }
    return std::string{key} + " accepts " + accepted + ", not \"" + std::string{value} + "\"";
  }
  if (key == SITE_BASE_URL_KEY) {
    if (value.empty()) {
      return {};
    }
    if (value.size() > SITE_BASE_URL_MAX_BYTES) {
      return std::string{SITE_BASE_URL_KEY} + " is longer than " +
             std::to_string(SITE_BASE_URL_MAX_BYTES) + " characters";
    }
    if (check_text_value(value, value.size()) == TextRule::not_utf8) {
      return std::string{SITE_BASE_URL_KEY} + " must be valid UTF-8";
    }
    if (!is_origin_url(value)) {
      return std::string{SITE_BASE_URL_KEY} + " must be a bare http:// or https:// origin";
    }
    return {};
  }
  if (key == SITE_CONTACT_EMAIL_KEY) {
    if (value.empty()) {
      return {};
    }
    if (check_text_value(value, value.size()) == TextRule::not_utf8) {
      return std::string{SITE_CONTACT_EMAIL_KEY} + " must be valid UTF-8";
    }
    if (!is_bare_email(value)) {
      return std::string{SITE_CONTACT_EMAIL_KEY} + " must be a bare email address";
    }
    return {};
  }
  if (key == SITE_LOCALES_KEY) {
    auto tags = std::vector<std::string_view>{};
    return parse_locales(value, tags);
  }
  if (key == SITE_LOCALE_DEFAULT_KEY) {
    return locale_tag_refusal(value);
  }
  if (key == SITE_TIMEZONE_KEY) {
    return timezone_refusal(value);
  }
  auto cap = std::size_t{0};
  if (key == SITE_NAME_KEY) {
    cap = SITE_NAME_MAX_CODE_POINTS;
  } else if (key == SITE_TAGLINE_KEY) {
    cap = TAGLINE_MAX_CODE_POINTS;
  } else if (key == SITE_MAINTENANCE_MESSAGE_KEY) {
    cap = MAINTENANCE_MESSAGE_MAX_CODE_POINTS;
  } else {
    return {};
  }
  const auto name = std::string{key};
  const auto rule = check_text_value(value, cap);
  if (rule == TextRule::not_utf8) {
    return name + " must be valid UTF-8";
  }
  if (rule == TextRule::control_character) {
    return name + " must not contain control characters";
  }
  if (rule == TextRule::too_long) {
    return name + " must be at most " + std::to_string(cap) + " code points";
  }
  return {};
}

auto locale_pair_refusal(std::string_view locales, std::string_view locale_default) -> std::string {
  auto tags = std::vector<std::string_view>{};
  const auto list_refusal = parse_locales(locales, tags);
  if (!list_refusal.empty()) {
    return list_refusal;
  }
  const auto tag_refusal = locale_tag_refusal(locale_default);
  if (!tag_refusal.empty()) {
    return tag_refusal;
  }
  if (std::ranges::find(tags, locale_default) == tags.end()) {
    return std::string{SITE_LOCALE_DEFAULT_KEY} +
           " must be one of the locales listed in " + std::string{SITE_LOCALES_KEY};
  }
  return {};
}

auto writes_a_secret(const std::vector<CatalogueEntry>& catalogue,
                     const std::vector<SettingChange>& changes) -> bool {
  return std::ranges::any_of(changes, [&catalogue](const SettingChange& change) {
    const auto* entry = entry_for(catalogue, change.key);
    return entry != nullptr && entry->tier == SECRET_TIER;
  });
}

/// @brief Turns a form value into what the row may hold: a secret is sealed here, and an empty secret keeps the value
/// that is already stored.
///
/// This is the one function that writes a settings row, so the seal lives here rather than in the route: every caller —
/// the settings form, a plan, a test fixture — passes through it, and the schema's `settings_secret_is_sealed` CHECK is
/// the second line of defence rather than the only one.
auto stored_changes(const std::vector<CatalogueEntry>& catalogue, const std::vector<SettingChange>& changes)
    -> Result<std::vector<SettingChange>> {
  auto stored = std::vector<SettingChange>{};
  for (const auto& change : changes) {
    const auto* entry = entry_for(catalogue, change.key);
    if (entry == nullptr || entry->tier != SECRET_TIER) {
      stored.push_back(change);
      continue;
    }
    if (change.value.empty()) {
      continue;
    }
    const auto sealer = cms::seal::sealer();
    if (!sealer) {
      return std::unexpected(sealer.error());
    }
    const auto sealed = sealer->seal(change.value);
    if (!sealed) {
      return std::unexpected(sealed.error());
    }
    stored.push_back(SettingChange{.key = change.key, .value = *sealed});
  }
  return stored;
}

auto apply_settings(db::connection& database, const std::vector<CatalogueEntry>& catalogue,
                    const std::vector<SettingChange>& changes, const Actor& actor)
    -> Result<void> {
  // Everything is validated before anything is written: a form that carries one bad row must not leave the
  // rest of it applied.
  for (const auto& change : changes) {
    const auto* entry = entry_for(catalogue, change.key);
    if (entry == nullptr) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "\"" + change.key + "\" is not a setting this build knows"));
    }
    if (!matches_kind(entry->kind, change.value)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         change.key + " expects a " + entry->kind));
    }
    const auto refusal = key_refusal(entry->key, change.value);
    if (!refusal.empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, refusal));
    }
  }

  if (!is_actor_kind(actor.kind)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "a settings write needs a known actor kind, not \"" +
                                         actor.kind + "\""));
  }
  if (!has_uuid_shape(actor.id)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "a settings write needs the actor's id"));
  }

  const auto effective = [&](std::string_view key, const std::string* incoming) -> std::string {
    if (incoming != nullptr) {
      return *incoming;
    }
    for (const auto& row : database(sqlpp::select(db::settings.valueText)
                                        .from(db::settings)
                                        .where(db::settings.key == std::string{key}))) {
      return std::string{row.valueText};
    }
    return std::string{setting_default_of(key)};
  };
  const auto* incoming_locales = static_cast<const std::string*>(nullptr);
  const auto* incoming_default = static_cast<const std::string*>(nullptr);
  for (const auto& change : changes) {
    if (change.key == SITE_LOCALES_KEY) {
      incoming_locales = &change.value;
    } else if (change.key == SITE_LOCALE_DEFAULT_KEY) {
      incoming_default = &change.value;
    }
  }
  auto locales = std::string{};
  auto locale_default = std::string{};
  try {
    locales = effective(SITE_LOCALES_KEY, incoming_locales);
    locale_default = effective(SITE_LOCALE_DEFAULT_KEY, incoming_default);
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  const auto pair_refusal = locale_pair_refusal(locales, locale_default);
  if (!pair_refusal.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, pair_refusal));
  }

  try {
    // The settings trigger reads the actor from the session, and `SET LOCAL` cannot bind a parameter, so
    // the known kind and the id's checked shape are what make the pasted literals safe.
    const auto set_actor_id = sqlpp::verbatim("SET LOCAL cms.actor_id = '" + actor.id + "'");
    const auto set_actor_kind = sqlpp::verbatim("SET LOCAL cms.actor_kind = '" + actor.kind + "'");
    for (const auto& statement : {set_actor_id, set_actor_kind}) {
      const auto rows_set = database.execute(statement, db::bindings_for(statement));
      (void)rows_set;
    }

    const auto stored = stored_changes(catalogue, changes);
    if (!stored) {
      return std::unexpected(stored.error());
    }
    for (const auto& change : *stored) {
      const auto* entry = entry_for(catalogue, change.key);
      store(database, *entry, change.value, actor);
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error::make(ErrorCode::unavailable, error.what()));
  }
  return {};
}

}  // namespace cms::api
