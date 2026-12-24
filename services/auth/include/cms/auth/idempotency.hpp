#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::int64_t IDEMPOTENCY_TTL_SECONDS = 7LL * 86400LL;
inline constexpr std::size_t MAX_IDEMPOTENCY_KEY_BYTES = 256;

/// @brief Outcome of claiming an idempotency key for one mutating RPC.
struct IdempotencyClaim {
  /// @brief True when a completed request already holds this key with the same request digest.
  bool replay{false};
  std::string caller_service;
  std::string rpc_name;
  std::string key;
  /// @brief SHA-256 hex of the canonical request digest; detects key reuse with another payload.
  std::string fingerprint;
  /// @brief Resource reference stored by the completed request; only meaningful when replay is true.
  std::string resource_id;
};

/// @brief Serialises concurrent requests on the key, replays a finished result, or reserves the key.
///
/// Takes a transaction-scoped advisory lock keyed by (caller_service, rpc_name, idempotency_key)
/// so two concurrent requests with the same key cannot both run the domain write. A key already
/// recorded with a different request digest is a conflict; with the same digest it is a replay.
/// @param tx Active transaction; the lock is held until commit or rollback.
/// @param caller_service Verified caller service name.
/// @param rpc_name RPC namespace.
/// @param idempotency_key Caller key; empty disables idempotency and yields a no-op claim.
/// @param digest_input Canonical request text whose SHA-256 is the fingerprint.
[[nodiscard]] auto claim_idempotency(db::PgTransaction& tx, std::string_view caller_service,
                                     std::string_view rpc_name, std::string_view idempotency_key,
                                     std::string_view digest_input) -> Result<IdempotencyClaim>;

/// @brief Records the completed result for a claimed key; no-op for empty keys and replays.
[[nodiscard]] auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                                      std::string_view resource_id) -> Result<void>;

}  // namespace cms::auth
