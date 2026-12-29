#include "pages_common.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace cms::gateway::pages {
namespace {

using detail::format_timestamp;
using detail::heading;
using detail::shell_options;
using html::attr;
using html::element;
using ui::Html;

Html page_with_shell(const SessionActor& actor, std::string_view locale, std::string_view title,
                     const Html& body, std::string_view raw_query = "") {
  return ui::page_shell(shell_options(actor, locale, title, "admin", {}, raw_query), body);
}

Html admin_link(std::string_view path, std::string_view label, std::string_view key,
                std::string_view active, std::string_view locale) {
  std::vector<html::Attribute> attrs{attr("href", ui::localized_href(path, locale)),
                                     attr("class", "nav-link")};
  if (key == active) {
    attrs.push_back(attr("aria-current", "page"));
  }
  return element("a", attrs, {Html(label)});
}

Html admin_links(std::string_view active, std::string_view locale) {
  const auto& text = ui::strings(locale);
  return element(
      "nav",
      {attr("aria-label", "Admin sections"), attr("class", "mt-4 flex flex-wrap gap-3")},
      {admin_link("/admin", text.overview, "overview", active, locale),
       admin_link("/admin/accounts", text.accounts, "accounts", active, locale),
       admin_link("/admin/settings", text.settings, "settings", active, locale),
       admin_link("/admin/audit", text.audit, "audit", active, locale)});
}

std::string account_role_label(std::string_view role) {
  if (role == "admin") {
    return "Administrator";
  }
  if (role == "teacher") {
    return "Teacher";
  }
  if (role == "learner") {
    return "Learner";
  }
  return "Member";
}

std::string account_status_label(std::string_view status) {
  if (status == "active") {
    return "Active";
  }
  if (status == "pending_approval") {
    return "Pending approval";
  }
  if (status == "unverified") {
    return "Unverified";
  }
  if (status == "verified") {
    return "Verified";
  }
  if (status == "closed") {
    return "Closed";
  }
  return "Unknown status";
}

std::string audit_action_label(std::string_view action) {
  if (action == "config.apply") {
    return "Configuration applied";
  }
  if (action == "account.approved") {
    return "Account approved";
  }
  return "Administrative action";
}

std::string audit_target_label(std::string_view target) {
  if (target == "config") {
    return "Configuration";
  }
  if (target.rfind("a-", 0) == 0) {
    return "Account";
  }
  return "Record";
}

std::string service_state_label(std::string_view state) {
  if (state == "ok") {
    return "Operational";
  }
  if (state == "degraded") {
    return "Degraded";
  }
  if (state == "down") {
    return "Unavailable";
  }
  return "Unknown";
}

}  // namespace

Html admin_overview(const SessionActor& actor, std::string_view locale,
                    const AdminOverview& overview, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.admin_control_panel);
  body += admin_links("overview", locale);
  std::vector<Html> cards{
      ui::card("Pending accounts", ui::paragraph(std::to_string(overview.pending_accounts))),
      ui::card("Active accounts", ui::paragraph(std::to_string(overview.active_accounts))),
      ui::card("Configuration version", ui::paragraph(std::to_string(overview.config_version))),
      ui::card("Audit rows", ui::paragraph(std::to_string(overview.audit_rows))),
  };
  body += element("div", {attr("class", "mt-6 grid gap-4")}, cards);
  ui::TableModel services;
  services.caption = "Service health";
  services.headers = {"Service", "State"};
  services.empty_message = "No service health rows are available.";
  for (const auto& [name, state] : overview.services) {
    services.rows.push_back({name, service_state_label(state)});
  }
  body += element("div", {attr("class", "mt-6")}, {ui::table(services)});
  return page_with_shell(actor, locale, text.admin_control_panel, body, raw_query);
}

Html admin_accounts(const SessionActor& actor, std::string_view locale,
                    const std::vector<AccountRow>& accounts, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.accounts);
  body += admin_links("accounts", locale);
  ui::TableModel table;
  table.caption = "Accounts";
  table.headers = {"Display name", "Email", "Role", "Status", "Organisation", "External"};
  table.empty_message = "No accounts have been created.";
  for (const AccountRow& account : accounts) {
    table.rows.push_back({account.display_name, account.email, account_role_label(account.role),
                          account_status_label(account.status), account.organisation,
                          account.is_external ? "Yes" : "No"});
  }
  body += element("div", {attr("class", "mt-6")}, {ui::table(table)});
  return page_with_shell(actor, locale, text.accounts, body, raw_query);
}

Html admin_settings(const SessionActor& actor, std::string_view locale,
                    const std::vector<SettingRow>& settings, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.settings);
  body += admin_links("settings", locale);
  ui::TableModel table;
  table.caption = "Active configuration";
  table.headers = {"Key", "Value", "Version"};
  table.empty_message = "No configuration rows are available.";
  for (const SettingRow& setting : settings) {
    table.rows.push_back({setting.key, setting.value, std::to_string(setting.version)});
  }
  body += element("div", {attr("class", "mt-6")}, {ui::table(table)});
  return page_with_shell(actor, locale, text.settings, body, raw_query);
}

Html admin_audit(const SessionActor& actor, std::string_view locale,
                 const std::vector<AuditRow>& audit, std::string_view raw_query) {
  const auto& text = ui::strings(locale);
  Html body = heading(text.audit);
  body += admin_links("audit", locale);
  ui::TableModel table;
  table.caption = "Audit log";
  table.headers = {"Time", "Actor", "Action", "Target"};
  table.empty_message = "No audit rows are available.";
  for (const AuditRow& row : audit) {
    table.rows.push_back({format_timestamp(row.at, locale), row.actor,
                          audit_action_label(row.action), audit_target_label(row.target)});
  }
  body += element("div", {attr("class", "mt-6")}, {ui::table(table)});
  return page_with_shell(actor, locale, text.audit, body, raw_query);
}

}  // namespace cms::gateway::pages
