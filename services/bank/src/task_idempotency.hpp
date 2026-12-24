#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::bank::detail {

inline constexpr std::int64_t IDEMPOTENCY_TTL_HOURS = 168;
inline constexpr std::size_t MAX_IDEMPOTENCY_KEY_BYTES = 200;

/// @brief Result of reserving an idempotency key inside a bank transaction.
struct IdempotencyClaim {
  bool is_replay{false};
  std::string resource_id;
  std::string caller_service;
  std::string rpc_name;
  std::string key;
  std::string fingerprint;
};

/// @brief Serialises on the key, replays an earlier result, or reserves the key for this request.
/// @param tx Active transaction.
/// @param actor Caller identity scoping the key.
/// @param rpc_name RPC namespace.
/// @param idempotency_key Caller key; empty disables idempotency.
/// @param digest_input Canonical text of the request; its SHA-256 detects reuse with another payload.
/// @return Claim, or `conflict` when the key was used with a different payload.
[[nodiscard]] auto claim_idempotency(db::PgTransaction& tx, const authz::ActorContext& actor,
                                     std::string_view rpc_name, std::string_view idempotency_key,
                                     std::string_view digest_input) -> Result<IdempotencyClaim>;

/// @brief Records the resource produced by a claimed key.
/// @param tx Active transaction.
/// @param claim Claim returned by `claim_idempotency`.
/// @param resource_id Stable resource reference replayed on retry.
/// @return Success or a database error.
[[nodiscard]] auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                                      std::string_view resource_id) -> Result<void>;

}  // namespace cms::bank::detail
