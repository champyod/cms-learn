#include "service_config.hpp"

#include <charconv>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cms::control {
namespace {

constexpr std::string_view AUDIT_WRITER_ROLE = "cms_control_audit_writer";

[[nodiscard]] auto env_or(const cms::rpc::EnvLookup& lookup, std::string_view name,
                          std::string_view fallback) -> std::string {
  if (lookup) {
    if (auto value = lookup(name); value && !value->empty()) {
      return *value;
    }
  }
  return std::string(fallback);
}

[[nodiscard]] auto system_lookup() {
  return [](std::string_view name) -> std::optional<std::string> {
    const std::string key{name};
    const char* value = std::getenv(key.c_str());
    if (value == nullptr) {
      return std::nullopt;
    }
    return std::string(value);
  };
}

[[nodiscard]] auto trim_spaces(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return text;
}

[[nodiscard]] auto parse_uid_list(std::string_view env_name, std::string_view raw)
    -> Result<std::vector<std::uint32_t>> {
  std::vector<std::uint32_t> out;
  if (trim_spaces(raw).empty()) {
    return out;
  }
  std::size_t start = 0;
  while (start <= raw.size()) {
    const std::size_t comma = raw.find(',', start);
    const std::string_view token =
        trim_spaces(raw.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                      : comma - start));
    if (token.empty()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument,
                      std::string{env_name} + " contains an empty entry"));
    }
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (ec != std::errc{} || ptr != token.data() + token.size() ||
        value > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          std::string{env_name} + " must be a comma-separated list of numeric ids"));
    }
    out.push_back(static_cast<std::uint32_t>(value));
    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
  return out;
}

[[nodiscard]] auto is_operator_san(std::string_view san) noexcept -> bool {
  constexpr std::string_view PREFIX = "cms-ops-";
  if (!san.starts_with(PREFIX) || san.size() <= PREFIX.size()) {
    return false;
  }
  for (const char ch : san.substr(PREFIX.size())) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] auto parse_operator_san_list(std::string_view env_name, std::string_view raw)
    -> Result<std::vector<std::string>> {
  std::vector<std::string> out;
  if (trim_spaces(raw).empty()) {
    return out;
  }
  std::size_t start = 0;
  while (start <= raw.size()) {
    const std::size_t comma = raw.find(',', start);
    const std::string_view token =
        trim_spaces(raw.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                      : comma - start));
    if (token.empty() || !is_operator_san(token)) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument,
          std::string{env_name} + " entries must be comma-separated cms-ops-<name> SANs"));
    }
    out.emplace_back(token);
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return out;
}

[[nodiscard]] auto derive_uri_audit_dsn(std::string_view app_dsn, std::size_t scheme_end)
    -> Result<std::string> {
  const std::size_t authority_start = scheme_end + 3;
  const std::size_t authority_end = app_dsn.find_first_of("/?#", authority_start);
  const std::string_view authority =
      app_dsn.substr(authority_start, authority_end == std::string_view::npos
                                           ? std::string_view::npos
                                           : authority_end - authority_start);
  const std::size_t at_pos = authority.rfind('@');
  if (at_pos == std::string_view::npos || at_pos == 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "DATABASE_URL must carry a user to derive CMS_CONTROL_AUDIT_DATABASE_URL"));
  }
  const std::string_view userinfo = authority.substr(0, at_pos);
  const std::size_t colon = userinfo.find(':');
  const std::string_view username = colon == std::string_view::npos ? userinfo : userinfo.substr(0, colon);
  if (username.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "DATABASE_URL must carry a user to derive CMS_CONTROL_AUDIT_DATABASE_URL"));
  }
  std::string derived;
  derived.reserve(app_dsn.size() + AUDIT_WRITER_ROLE.size());
  derived.append(app_dsn.substr(0, authority_start));
  derived.append(AUDIT_WRITER_ROLE);
  derived.append(authority.substr(at_pos));
  derived.append(app_dsn.substr(authority_end == std::string_view::npos ? app_dsn.size()
                                                                        : authority_end));
  return derived;
}

[[nodiscard]] auto tokenize_keyword_dsn(std::string_view dsn) -> std::vector<std::string> {
  std::vector<std::string> tokens;
  std::size_t i = 0;
  while (i < dsn.size()) {
    while (i < dsn.size() && (dsn[i] == ' ' || dsn[i] == '\t' || dsn[i] == '\n')) {
      ++i;
    }
    if (i >= dsn.size()) {
      break;
    }
    std::string token;
    while (i < dsn.size() && dsn[i] != ' ' && dsn[i] != '\t' && dsn[i] != '\n') {
      if (dsn[i] == '\'' ) {
        ++i;
        while (i < dsn.size() && dsn[i] != '\'') {
          if (dsn[i] == '\\' && i + 1 < dsn.size()) {
            ++i;
          }
          token.push_back(dsn[i]);
          ++i;
        }
        if (i < dsn.size()) {
          ++i;
        }
        continue;
      }
      token.push_back(dsn[i]);
      ++i;
    }
    tokens.push_back(std::move(token));
  }
  return tokens;
}

[[nodiscard]] auto keyword_token_quote(std::string_view value) -> std::string {
  bool needs_quote = value.empty();
  for (const char ch : value) {
    if (ch == ' ' || ch == '\t' || ch == '\'' || ch == '\\') {
      needs_quote = true;
      break;
    }
  }
  if (!needs_quote) {
    return std::string(value);
  }
  std::string out{"'"};
  for (const char ch : value) {
    if (ch == '\'' || ch == '\\') {
      out.push_back('\\');
    }
    out.push_back(ch);
  }
  out.push_back('\'');
  return out;
}

[[nodiscard]] auto derive_keyword_audit_dsn(std::string_view app_dsn) -> Result<std::string> {
  const auto tokens = tokenize_keyword_dsn(app_dsn);
  bool has_user = false;
  std::string out;
  for (const auto& token : tokens) {
    const std::size_t eq = token.find('=');
    if (eq == std::string::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "DATABASE_URL keyword DSN token is malformed"));
    }
    const std::string_view key = trim_spaces(std::string_view{token}.substr(0, eq));
    const std::string_view value = trim_spaces(std::string_view{token}.substr(eq + 1));
    if (key == "password" || key == "passfile") {
      continue;
    }
    if (key == "user") {
      if (value.empty()) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "DATABASE_URL must carry a user to derive CMS_CONTROL_AUDIT_DATABASE_URL"));
      }
      has_user = true;
      if (!out.empty()) {
        out.push_back(' ');
      }
      out.append("user=");
      out.append(AUDIT_WRITER_ROLE);
      continue;
    }
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(key);
    out.push_back('=');
    out.append(keyword_token_quote(value));
  }
  if (!has_user) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "DATABASE_URL must carry a user to derive CMS_CONTROL_AUDIT_DATABASE_URL"));
  }
  return out;
}

}  // namespace

auto derive_audit_writer_dsn(std::string_view app_dsn) -> Result<std::string> {
  if (app_dsn.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "DATABASE_URL is required to derive audit DSN"));
  }
  const std::size_t scheme_end = app_dsn.find("://");
  if (scheme_end != std::string_view::npos) {
    const std::string_view scheme = app_dsn.substr(0, scheme_end);
    if (scheme != "postgres" && scheme != "postgresql") {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "DATABASE_URL scheme must be postgres://"));
    }
    return derive_uri_audit_dsn(app_dsn, scheme_end);
  }
  return derive_keyword_audit_dsn(app_dsn);
}

auto load_control_service_config_from_env(const cms::rpc::EnvLookup& lookup)
    -> Result<ControlServiceConfig> {
  cms::rpc::RuntimeConfigLoadOptions options;
  options.require_database_url = true;
  options.require_control_audit_database_url = false;
  auto runtime = cms::rpc::load_runtime_config_from_env(lookup, options);
  if (!runtime.has_value()) {
    return std::unexpected(runtime.error());
  }
  if (runtime->service != "control") {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "CMS_SERVICE must be control for the cms_control binary"));
  }
  ControlServiceConfig config;
  config.runtime = std::move(*runtime);
  config.admin_socket_path = env_or(lookup, "CMS_ADMIN_SOCKET", "/run/cmslearn/admin.sock");
  if (config.admin_socket_path.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_ADMIN_SOCKET must be non-empty"));
  }
  auto uids = parse_uid_list("CMS_CONTROL_UDS_ALLOWED_UIDS",
                             env_or(lookup, "CMS_CONTROL_UDS_ALLOWED_UIDS", "0"));
  if (!uids.has_value()) {
    return std::unexpected(uids.error());
  }
  auto gids = parse_uid_list("CMS_CONTROL_UDS_ALLOWED_GIDS",
                             env_or(lookup, "CMS_CONTROL_UDS_ALLOWED_GIDS", ""));
  if (!gids.has_value()) {
    return std::unexpected(gids.error());
  }
  config.admin_allowed_uids = std::move(*uids);
  config.admin_allowed_gids = std::move(*gids);
  config.admin_mtls_listen_addr =
      env_or(lookup, "CMS_ADMIN_MTLS_LISTEN_ADDR", "127.0.0.1:8444");
  if (auto valid = cms::rpc::validate_listen_address(config.admin_mtls_listen_addr); !valid) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "CMS_ADMIN_MTLS_LISTEN_ADDR: " + valid.error().message));
  }
  auto ro_sans = parse_operator_san_list(
      "CMS_ADMIN_MTLS_OPS_RO_SANS", env_or(lookup, "CMS_ADMIN_MTLS_OPS_RO_SANS", ""));
  if (!ro_sans.has_value()) {
    return std::unexpected(ro_sans.error());
  }
  auto admin_sans = parse_operator_san_list(
      "CMS_ADMIN_MTLS_OPS_ADMIN_SANS", env_or(lookup, "CMS_ADMIN_MTLS_OPS_ADMIN_SANS", ""));
  if (!admin_sans.has_value()) {
    return std::unexpected(admin_sans.error());
  }
  config.admin_ops_ro_sans = std::move(*ro_sans);
  config.admin_ops_admin_sans = std::move(*admin_sans);
  if (!config.runtime.control_audit_database_url.empty()) {
    config.audit_database_url = config.runtime.control_audit_database_url;
  } else {
    auto derived = derive_audit_writer_dsn(config.runtime.database_url);
    if (!derived.has_value()) {
      return std::unexpected(derived.error());
    }
    config.audit_database_url = std::move(*derived);
  }
  return config;
}

auto load_control_service_config() -> Result<ControlServiceConfig> {
  return load_control_service_config_from_env(system_lookup());
}

}  // namespace cms::control
