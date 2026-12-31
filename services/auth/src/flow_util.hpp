#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <cms/auth/principal_flows.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth::detail {

[[nodiscard]] auto ascii_lower(std::string_view text) -> std::string;
[[nodiscard]] auto trim_copy(std::string_view text) -> std::string;
[[nodiscard]] auto is_blank(std::string_view text) noexcept -> bool;
[[nodiscard]] auto parse_pg_text_array(std::string_view text) -> std::vector<std::string>;
[[nodiscard]] auto parse_int64_text(std::string_view text) -> Result<std::int64_t>;
[[nodiscard]] auto constant_time_equal(std::string_view lhs, std::string_view rhs) noexcept -> bool;
/// @brief Lowercase-trim-normalised SHA-256 hex digest of an account email for rate-limit keys.
[[nodiscard]] auto normalized_email_hash(std::string_view email) -> std::string;
[[nodiscard]] auto load_principal(db::PgTransaction& tx, std::string_view principal_id)
    -> Result<ResolvedPrincipal>;
[[nodiscard]] auto principal_from_row(const db::PgResult& res, int row) -> Result<ResolvedPrincipal>;

}  // namespace cms::auth::detail
