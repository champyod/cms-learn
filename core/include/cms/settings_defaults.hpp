#pragma once

#include <array>
#include <string_view>

namespace cms {

/// @brief One setting a service reads, with the value it assumes when the row is absent.
///
/// The table holds what an operator changed; this holds what the services do by default. Keeping the
/// defaults in code is what makes an absent row a known value rather than a missing fact, and it gives
/// the settings gate something to compare against the catalogue.
///
/// The declaration lives here rather than beside one service because two programs read it: the api reads a
/// setting through a snapshot and the judge reads one while preparing a run, and a second copy of this list
/// would let the two disagree about what an unset site means.
struct SettingDefault {
  std::string_view key;
  std::string_view value;
};

inline constexpr std::array k_setting_defaults{
    SettingDefault{"site.registration_open", "false"},
    SettingDefault{"site.registration_domain_allowlist", ""},
    SettingDefault{"site.registration_requires_approval", "true"},
    SettingDefault{"site.registration_requires_email", "true"},
    // ADR 0064's rule in the words a guardian reads: the same sentence the signup page and the policy page
    // render, so a school can replace it once and both say it.
    SettingDefault{"site.retention_notice",
                   "A learner's data is kept while the account exists, deleted with it, and a request to "
                   "remove it may be made at any time."},
    SettingDefault{"identity.elevation_minutes", "10"},
    SettingDefault{"identity.session_absolute_hours", "12"},
    SettingDefault{"identity.password_min_length", "12"},
    SettingDefault{"identity.argon2_memory_kib", "65536"},
    SettingDefault{"identity.argon2_iterations", "3"},
    // The dialect a task compiles with when it declares none and the operator has not set one. IOI's
    // contest environment publishes `g++ -DEVAL -std=gnu++17 -O2 -pipe -static -s`, so the gnu spelling is
    // what a learner practising for that contest meets.
    SettingDefault{"judge.cpp_standard", "gnu++17"},
    // The failing case named with its runtime: the level that teaches without handing out the case data.
    SettingDefault{"judge.verdict_detail", "3"},
    SettingDefault{"mail.enabled", "false"},
    SettingDefault{"mail.host", ""},
    SettingDefault{"mail.port", "587"},
    SettingDefault{"mail.username", ""},
    SettingDefault{"mail.password", ""},
    SettingDefault{"mail.from_address", ""},
    SettingDefault{"mail.starttls", "true"},
};

/// @brief The declared default for @p key, or an empty view when no default is declared.
[[nodiscard]] constexpr auto setting_default_of(std::string_view key) noexcept -> std::string_view {
  for (const auto& entry : k_setting_defaults) {
    if (entry.key == key) {
      return entry.value;
    }
  }
  return {};
}

}  // namespace cms
