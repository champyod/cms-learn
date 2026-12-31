#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <cms/auth/principal_flows.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

/// @brief Admin-facing account row derived from principals and OIDC links.
struct AccountSummary {
  std::string principal_id;
  std::string email;
  std::string display_name;
  std::string role;
  std::string status;
  std::string organization_id;
  std::string organization_name;
  bool is_external{false};
  std::int64_t created_at_epoch{0};
};

/// @brief One page of admin account listing.
struct AccountPage {
  std::vector<AccountSummary> accounts;
  std::string next_page_token;
  bool has_more{false};
  std::int64_t total{0};
};

/// @brief Aggregate counts by principal status.
struct AccountStats {
  std::int64_t pending{0};
  std::int64_t active{0};
  std::int64_t suspended{0};
  std::int64_t closed{0};
  std::int64_t total{0};
};

/// @brief Filters for ListAccounts; empty strings mean no filter for that dimension.
struct AccountQuery {
  std::int32_t page_size{50};
  std::string page_token;
  std::string search;
  std::string status_filter;
  std::string role_filter;
};

/// @brief Lists accounts ordered by descending principal id with keyset pagination.
[[nodiscard]] auto list_accounts(db::PgTransaction& tx, const AuthFlowConfig& config,
                                 const AccountQuery& query) -> Result<AccountPage>;

/// @brief Counts principals grouped by lifecycle status.
[[nodiscard]] auto get_account_stats(db::PgTransaction& tx) -> Result<AccountStats>;

/// @brief Maps the internal principal kind to the admin AccountRole name.
[[nodiscard]] auto account_role_from_kind(std::string_view kind) noexcept -> std::string_view;

/// @brief Creates one active principal with a password hash and capability list; email must be unique.
[[nodiscard]] auto create_account(db::PgTransaction& tx, std::string_view email,
                                  std::string_view display_name, std::string_view kind,
                                  std::string_view password_hash,
                                  std::span<const std::string> capabilities)
    -> Result<std::string>;

}  // namespace cms::auth
