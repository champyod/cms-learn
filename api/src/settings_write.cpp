#include <cms/api/settings_write.hpp>

#include <cms/approval_mode.hpp>
#include <cms/seal.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>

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
constexpr std::string_view SITE_LOCALE_DEFAULT_KEY = "site.locale_default";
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
  if (key == SITE_LOCALE_DEFAULT_KEY) {
    if (value == "th" || value == "en") {
      return {};
    }
    return std::string{SITE_LOCALE_DEFAULT_KEY} + " must be th or en";
  }
  auto cap = std::size_t{0};
  if (key == SITE_NAME_KEY) {
    cap = SITE_NAME_MAX_CODE_POINTS;
  } else if (key == SITE_TAGLINE_KEY) {
    cap = TAGLINE_MAX_CODE_POINTS;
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
