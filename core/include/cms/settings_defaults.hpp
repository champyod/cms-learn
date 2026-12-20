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
    // site
    SettingDefault{"site.name", "CMS Learn"},
    SettingDefault{"site.tagline", ""},
    SettingDefault{"site.base_url", ""},
    SettingDefault{"site.contact_email", ""},
    SettingDefault{"site.locale_default", "th"},
    SettingDefault{"site.locales", "th,en"},
    SettingDefault{"site.timezone", "Asia/Bangkok"},
    SettingDefault{"site.maintenance_mode", "false"},
    SettingDefault{"site.maintenance_message", ""},
    SettingDefault{"site.announcement", ""},
    SettingDefault{"site.announcement_level", "info"},
    // brand
    SettingDefault{"brand.logo_light", "/static/logo-light.svg"},
    SettingDefault{"brand.logo_dark", "/static/logo-dark.svg"},
    SettingDefault{"brand.favicon", "/static/favicon.svg"},
    SettingDefault{"brand.color_primary", "#1d4ed8"},
    SettingDefault{"brand.color_accent", "#0f766e"},
    SettingDefault{"brand.theme", "auto"},
    SettingDefault{"brand.font_heading", "sans"},
    SettingDefault{"brand.font_body", "sans"},
    SettingDefault{"brand.footer_text", ""},
    // nav
    SettingDefault{"nav.items", "tasks:/tasks,progress:/progress"},
    SettingDefault{"nav.hidden_items", ""},
    // ui
    SettingDefault{"ui.page_size", "25"},
    SettingDefault{"ui.editor_theme", "light"},
    SettingDefault{"ui.editor_font_size", "14"},
    SettingDefault{"ui.show_leaderboard", "true"},
    SettingDefault{"ui.show_scores_during_contest", "false"},
    SettingDefault{"ui.show_hints", "true"},
    SettingDefault{"ui.solutions_visible_after", "accept"},
    SettingDefault{"ui.timer_visible", "true"},
    SettingDefault{"ui.excerpt_length", "240"},
    // content
    SettingDefault{"content.max_upload_bytes", "10485760"},
    SettingDefault{"content.allowed_image_types", "image/png,image/jpeg,image/webp,image/svg+xml"},
    SettingDefault{"content.image_max_dimension", "2048"},
    SettingDefault{"content.image_quality", "82"},
    SettingDefault{"content.slug_pattern", "^[a-z0-9]+(-[a-z0-9]+)*$"},
    SettingDefault{"content.markdown_enabled", "true"},
    SettingDefault{"content.assets_path", "/cdn"},
    SettingDefault{"content.assets_cache_seconds", "31536000"},
    // tasks
    // Which generated tasks need an administrator's approval before publishing (ADR 0073).
    SettingDefault{"tasks.approval_mode", "off"},
    // storage
    SettingDefault{"storage.endpoint", "http://objects:8333"},
    SettingDefault{"storage.region", "us-east-1"},
    SettingDefault{"storage.bucket_public", "cmslearn-public"},
    SettingDefault{"storage.bucket_private", "cmslearn-private"},
    SettingDefault{"storage.key_prefix", ""},
    SettingDefault{"storage.path_style", "true"},
    SettingDefault{"storage.object_max_bytes", "268435456"},
    SettingDefault{"storage.presign_ttl_seconds", "0"},
    // judge
    SettingDefault{"judge.enabled", "true"},
    SettingDefault{"judge.concurrency", "4"},
    SettingDefault{"judge.time_limit_ms", "1000"},
    SettingDefault{"judge.wall_limit_ms", "10000"},
    SettingDefault{"judge.memory_bytes", "268435456"},
    SettingDefault{"judge.memory_reserved_bytes", "536870912"},
    SettingDefault{"judge.stack_bytes", "67108864"},
    SettingDefault{"judge.disk_bytes", "67108864"},
    SettingDefault{"judge.process_limit", "32"},
    SettingDefault{"judge.compile_timeout_ms", "20000"},
    SettingDefault{"judge.output_limit_bytes", "1048576"},
    SettingDefault{"judge.queue_depth_limit", "256"},
    SettingDefault{"judge.max_attempts", "3"},
    // identity
    SettingDefault{"identity.session_idle_minutes", "30"},
    SettingDefault{"identity.lockout_threshold", "10"},
    SettingDefault{"identity.lockout_minutes", "15"},
    SettingDefault{"identity.revoke_on_password_change", "true"},
    // http
    SettingDefault{"http.request_timeout_seconds", "15"},
    SettingDefault{"http.max_body_bytes", "1048576"},
    SettingDefault{"http.trust_proxy_hops", "1"},
    SettingDefault{"http.hsts_max_age", "31536000"},
    SettingDefault{"http.csp_report_only", "false"},
    SettingDefault{"http.cors_origins", ""},
    SettingDefault{"http.workers", "4"},
    // observability
    SettingDefault{"observability.log_level", "info"},
    SettingDefault{"observability.metrics_enabled", "true"},
    SettingDefault{"observability.metrics_path", "/metrics"},
    SettingDefault{"observability.trace_sample_per_mille", "0"},
    SettingDefault{"observability.alert_queue_depth", "64"},
    SettingDefault{"observability.alert_latency_p95_ms", "500"},
    // audit
    SettingDefault{"audit.retention_days", "365"},
    SettingDefault{"audit.record_client_ip", "false"},
    // backup
    SettingDefault{"backup.enabled", "true"},
    SettingDefault{"backup.schedule", "0 3 * * *"},
    SettingDefault{"backup.retention_daily", "7"},
    SettingDefault{"backup.retention_weekly", "4"},
    SettingDefault{"backup.retention_monthly", "3"},
    SettingDefault{"backup.age_recipient", ""},
    SettingDefault{"backup.offsite_url", ""},
    // features
    SettingDefault{"features.contests", "true"},
    SettingDefault{"features.practice", "true"},
    SettingDefault{"features.forum", "false"},
    SettingDefault{"features.certificates", "false"},
    SettingDefault{"features.search", "true"},
    SettingDefault{"features.profile_editing", "true"}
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
