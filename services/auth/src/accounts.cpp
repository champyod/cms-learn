#include <cms/auth/accounts.hpp>

#include <array>
#include <cstddef>

#include <cms/auth/base64url.hpp>
#include <cms/auth/uuid.hpp>

#include "flow_util.hpp"

namespace cms::auth {
namespace {

constexpr std::int32_t DEFAULT_PAGE_SIZE = 50;
constexpr std::int32_t MAX_PAGE_SIZE = 200;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto role_kind_mapping(std::string_view role_filter) -> Result<std::string> {
  if (role_filter == "learner") {
    return std::string("learner");
  }
  if (role_filter == "admin") {
    return std::string("admin");
  }
  if (role_filter == "teacher") {
    return std::string("service");
  }
  return std::unexpected(invalid("unknown role_filter value"));
}

auto valid_status_filter(std::string_view status) -> bool {
  return status == "pending" || status == "active" || status == "suspended" || status == "closed";
}

auto decode_page_token(std::string_view token) -> Result<std::optional<std::string>> {
  if (token.empty()) {
    return std::optional<std::string>{};
  }
  auto decoded = decode_b64url(token);
  if (!decoded) {
    return std::unexpected(invalid("page_token is malformed"));
  }
  const std::string id(reinterpret_cast<const char*>(decoded->data()), decoded->size());
  if (!is_valid_uuid_text(id)) {
    return std::unexpected(invalid("page_token does not name a valid principal"));
  }
  return std::optional<std::string>{id};
}

struct FilterSql {
  std::string clause;
  std::vector<db::PgParam> params;
};

auto build_filters(const AccountQuery& query, const std::optional<std::string>& cursor,
                   FilterSql& out) -> Result<void> {
  if (!query.status_filter.empty()) {
    if (!valid_status_filter(query.status_filter)) {
      return std::unexpected(invalid("unknown status_filter value"));
    }
    out.clause += out.params.empty() ? " WHERE p.status = $" : " AND p.status = $";
    out.clause += std::to_string(out.params.size() + 1);
    out.params.push_back(db::PgParam::text(query.status_filter));
  }
  if (!query.role_filter.empty()) {
    auto kind = role_kind_mapping(query.role_filter);
    if (!kind) {
      return std::unexpected(kind.error());
    }
    out.clause += out.params.empty() ? " WHERE p.kind = $" : " AND p.kind = $";
    out.clause += std::to_string(out.params.size() + 1);
    out.params.push_back(db::PgParam::text(*kind));
  }
  if (!query.search.empty()) {
    if (query.search.size() > 320) {
      return std::unexpected(invalid("search term too long"));
    }
    const std::string marker = std::to_string(out.params.size() + 1);
    out.clause += out.params.empty() ? " WHERE (" : " AND (";
    out.clause += "position(lower($" + marker + ") in lower(p.email)) > 0"
                  " OR position(lower($" + marker + ") in lower(p.display_name)) > 0)";
    out.params.push_back(db::PgParam::text(query.search));
  }
  if (cursor) {
    out.clause += out.params.empty() ? " WHERE p.id < $" : " AND p.id < $";
    out.clause += std::to_string(out.params.size() + 1) + "::uuid";
    out.params.push_back(db::PgParam::text(*cursor));
  }
  return {};
}

auto find_org_label(const AuthFlowConfig& config, std::string_view provider_id) -> std::string {
  if (provider_id.empty()) {
    return {};
  }
  const auto* provider = find_oidc_provider(config, provider_id);
  return provider != nullptr ? provider->label : std::string(provider_id);
}

auto build_row(const db::PgResult& res, int row, const AuthFlowConfig& config)
    -> Result<AccountSummary> {
  AccountSummary out;
  out.principal_id = std::string(res.text(row, 0));
  out.email = std::string(res.text(row, 1));
  out.display_name = std::string(res.text(row, 2));
  out.role = std::string(account_role_from_kind(res.text(row, 3)));
  out.status = std::string(res.text(row, 4));
  auto created = detail::parse_int64_text(res.text(row, 5));
  if (!created) {
    return std::unexpected(created.error());
  }
  out.created_at_epoch = *created;
  if (!res.is_null(row, 6)) {
    out.organization_id = std::string(res.text(row, 6));
    out.organization_name = find_org_label(config, out.organization_id);
  }
  out.is_external = res.text(row, 7) == "t" || res.text(row, 7) == "true";
  return out;
}

}  // namespace

auto account_role_from_kind(std::string_view kind) noexcept -> std::string_view {
  if (kind == "learner") {
    return "learner";
  }
  if (kind == "admin") {
    return "admin";
  }
  if (kind == "service") {
    return "teacher";
  }
  return "";
}

auto list_accounts(db::PgTransaction& tx, const AuthFlowConfig& config, const AccountQuery& query)
    -> Result<AccountPage> {
  std::int32_t page_size = query.page_size <= 0 ? DEFAULT_PAGE_SIZE : query.page_size;
  if (page_size > MAX_PAGE_SIZE) {
    page_size = MAX_PAGE_SIZE;
  }
  auto cursor = decode_page_token(query.page_token);
  if (!cursor) {
    return std::unexpected(cursor.error());
  }
  FilterSql full;
  FilterSql count_only;
  if (auto built = build_filters(query, *cursor, full); !built) {
    return std::unexpected(built.error());
  }
  if (auto built = build_filters(query, std::nullopt, count_only); !built) {
    return std::unexpected(built.error());
  }
  const std::string select_sql =
      "SELECT p.id::text, p.email, p.display_name, p.kind, p.status,"
      "       EXTRACT(EPOCH FROM p.created_at)::bigint::text,"
      "       (SELECT oi.provider_id FROM oidc_identities oi WHERE oi.principal_id = p.id"
      "        ORDER BY oi.created_at LIMIT 1),"
      "       EXISTS (SELECT 1 FROM oidc_identities oi WHERE oi.principal_id = p.id)::text"
      " FROM principals p" +
      full.clause + " ORDER BY p.id DESC LIMIT $" + std::to_string(full.params.size() + 1);
  auto page_params = full.params;
  page_params.push_back(db::PgParam::int32(page_size + 1));
  auto rows = tx.exec_params(select_sql, page_params);
  if (!rows) {
    return std::unexpected(rows.error());
  }
  AccountPage out;
  const int limit = static_cast<int>(rows->row_count());
  for (int row = 0; row < limit && row < page_size; ++row) {
    auto built = build_row(*rows, row, config);
    if (!built) {
      return std::unexpected(built.error());
    }
    out.accounts.push_back(std::move(*built));
  }
  out.has_more = limit > page_size;
  if (out.has_more && !out.accounts.empty()) {
    const std::string last_id = out.accounts.back().principal_id;
    out.next_page_token = encode_b64url(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(last_id.data()), last_id.size()));
  }
  const std::string count_sql = "SELECT count(*)::text FROM principals p" + count_only.clause;
  auto count_res = tx.exec_params(count_sql, count_only.params);
  if (!count_res) {
    return std::unexpected(count_res.error());
  }
  auto total = detail::parse_int64_text(count_res->text(0, 0));
  if (!total) {
    return std::unexpected(total.error());
  }
  out.total = *total;
  return out;
}

auto get_account_stats(db::PgTransaction& tx) -> Result<AccountStats> {
  constexpr std::string_view sql =
      "SELECT"
      "  count(*) FILTER (WHERE status = 'pending')::bigint::text,"
      "  count(*) FILTER (WHERE status = 'active')::bigint::text,"
      "  count(*) FILTER (WHERE status = 'suspended')::bigint::text,"
      "  count(*) FILTER (WHERE status = 'closed')::bigint::text,"
      "  count(*)::bigint::text"
      " FROM principals";
  auto res = tx.exec_params(sql, {});
  if (!res) {
    return std::unexpected(res.error());
  }
  std::array<Result<std::int64_t>, 5> values = {
      detail::parse_int64_text(res->text(0, 0)), detail::parse_int64_text(res->text(0, 1)),
      detail::parse_int64_text(res->text(0, 2)), detail::parse_int64_text(res->text(0, 3)),
      detail::parse_int64_text(res->text(0, 4))};
  for (const auto& value : values) {
    if (!value) {
      return std::unexpected(value.error());
    }
  }
  return AccountStats{*values[0], *values[1], *values[2], *values[3], *values[4]};
}

auto format_text_array(std::span<const std::string> values) -> std::string {
  std::string out{"{"};
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index > 0) {
      out.push_back(',');
    }
    out.push_back('"');
    for (const char ch : values[index]) {
      if (ch == '"' || ch == '\\') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    out.push_back('"');
  }
  out.push_back('}');
  return out;
}

auto create_account(db::PgTransaction& tx, std::string_view email, std::string_view display_name,
                    std::string_view kind, std::string_view password_hash,
                    std::span<const std::string> capabilities) -> Result<std::string> {
  const std::string normalized_email = detail::ascii_lower(detail::trim_copy(email));
  const std::string name = detail::trim_copy(display_name);
  if (normalized_email.empty() || normalized_email.size() > 320 ||
      normalized_email.find('@') == std::string::npos) {
    return std::unexpected(invalid("account email is malformed"));
  }
  if (name.empty() || name.size() > 128) {
    return std::unexpected(invalid("account username is malformed"));
  }
  if (kind != "learner" && kind != "admin" && kind != "service") {
    return std::unexpected(invalid("account role is unknown"));
  }
  if (password_hash.empty()) {
    return std::unexpected(invalid("account password hash is empty"));
  }
  const std::array<db::PgParam, 1> email_params{db::PgParam::text(normalized_email)};
  auto existing = tx.exec_params(
      "SELECT id::text FROM principals WHERE lower(email) = lower($1) AND status <> 'closed'"
      " LIMIT 1",
      email_params);
  if (!existing) {
    return std::unexpected(existing.error());
  }
  if (existing->row_count() > 0) {
    return std::unexpected(Error::make(ErrorCode::conflict, "email already has an active account"));
  }
  auto id = generate_uuid_v7();
  if (!id) {
    return std::unexpected(id.error());
  }
  const std::string caps = format_text_array(capabilities);
  const std::array<db::PgParam, 6> params{db::PgParam::text(*id), db::PgParam::text(kind),
                                          db::PgParam::text(normalized_email),
                                          db::PgParam::text(name),
                                          db::PgParam::text(password_hash),
                                          db::PgParam::text(caps)};
  auto inserted = tx.exec_params(
      "INSERT INTO principals"
      " (id, kind, email, display_name, status, preferred_locale, password_hash, capabilities)"
      " VALUES ($1::uuid, $2, $3, $4, 'active', 'en', $5, $6::text[])"
      " RETURNING id::text",
      params);
  if (!inserted) {
    return std::unexpected(inserted.error());
  }
  return std::string(inserted->text(0, 0));
}

}  // namespace cms::auth
