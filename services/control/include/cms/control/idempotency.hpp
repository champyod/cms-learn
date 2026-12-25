#pragma once

#include <cstdint>
#include <memory>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::control {

inline constexpr std::int64_t IDEMPOTENCY_TTL_HOURS = 7 * 24;

/// @brief Deletes idempotency keys whose retention window has elapsed.
/// @param pool Pool used to execute the delete.
/// @return Number of expired rows removed, or an error when the delete fails.
[[nodiscard]] auto prune_expired_idempotency_keys(const std::shared_ptr<cms::db::PgPool>& pool)
    -> Result<std::int64_t>;

}  // namespace cms::control
