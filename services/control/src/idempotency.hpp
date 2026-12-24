#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::control::detail {

/// @brief Loads a non-expired idempotency response reference inside the caller's transaction.
[[nodiscard]] auto load_idempotency_response(cms::db::PgTransaction& tx,
                                             std::string_view caller_service,
                                             std::string_view rpc_name,
                                             std::string_view idempotency_key)
    -> Result<std::optional<std::string>>;

/// @brief Persists an idempotency response reference inside the caller's transaction.
[[nodiscard]] auto store_idempotency_response(cms::db::PgTransaction& tx,
                                              std::string_view caller_service,
                                              std::string_view rpc_name,
                                              std::string_view idempotency_key,
                                              std::string_view response_ref) -> Result<void>;

/// @brief Serializes concurrent transactions sharing one caller-scoped idempotency key.
[[nodiscard]] auto lock_idempotency_key(cms::db::PgTransaction& tx,
                                        std::string_view caller_service, std::string_view rpc_name,
                                        std::string_view idempotency_key) -> Result<void>;

/// @brief Computes a deterministic lowercase SHA-256 fingerprint over length-prefixed fields.
[[nodiscard]] auto fingerprint_fields(std::span<const std::string_view> fields) -> std::string;

}  // namespace cms::control::detail
