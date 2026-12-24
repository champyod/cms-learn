#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::int64_t CHALLENGE_TTL_SECONDS = 300;
inline constexpr std::int64_t OIDC_STATE_TTL_SECONDS = 600;
inline constexpr std::size_t CHALLENGE_BYTES = 32;

/// @brief Kind discriminator stored in auth_challenges.kind.
enum class ChallengeKind : std::uint8_t {
  totp_login,
  passkey_register,
  passkey_assertion,
};

/// @brief Validated, consumed challenge row.
struct ChallengeRecord {
  std::string id;
  ChallengeKind kind{ChallengeKind::totp_login};
  std::optional<std::string> principal_id;
  std::array<std::uint8_t, CHALLENGE_BYTES> challenge{};
  std::int64_t expires_at_epoch{0};
};

/// @brief Pending OIDC authorize state row consumed on callback.
struct OidcStateRecord {
  std::string provider_id;
  std::string redirect_uri;
  std::string return_to;
  std::string nonce;
  std::string pkce_verifier;
};

/// @brief Returns the database server's current Unix epoch seconds.
[[nodiscard]] auto db_now_epoch(db::PgTransaction& tx) -> Result<std::int64_t>;

/// @brief Converts a challenge kind to its stored wire string.
[[nodiscard]] auto challenge_kind_to_string(ChallengeKind kind) -> std::string_view;

/// @brief Stores a single-use challenge row and returns its UUID.
[[nodiscard]] auto create_challenge(db::PgTransaction& tx, ChallengeKind kind,
                                    std::optional<std::string_view> principal_id,
                                    std::span<const std::uint8_t> challenge,
                                    std::int64_t ttl_seconds = CHALLENGE_TTL_SECONDS,
                                    std::string_view user_agent = "",
                                    std::optional<std::string_view> client_ip = std::nullopt)
    -> Result<std::string>;

/// @brief Atomically consumes a challenge; rejects missing, expired, used, or wrong-kind rows.
[[nodiscard]] auto consume_challenge(db::PgTransaction& tx, std::string_view challenge_id,
                                     ChallengeKind kind) -> Result<ChallengeRecord>;

/// @brief Stores an OIDC authorize state row keyed by the SHA-256 of the opaque state token.
[[nodiscard]] auto create_oidc_state(db::PgTransaction& tx, std::string_view state_plain,
                                     const OidcStateRecord& record,
                                     std::int64_t ttl_seconds = OIDC_STATE_TTL_SECONDS,
                                     std::optional<std::string_view> client_ip = std::nullopt)
    -> Result<void>;

/// @brief Atomically consumes an OIDC state row; rejects missing, expired, or already-used state.
[[nodiscard]] auto consume_oidc_state(db::PgTransaction& tx, std::string_view state_plain)
    -> Result<OidcStateRecord>;

/// @brief Counts of expired interactive rows removed by prune_expired_auth_rows.
struct PrunedAuthRows {
  std::int64_t challenges{0};
  std::int64_t oidc_states{0};
};

/// @brief Deletes expired challenges and OIDC states that are past their retention grace period.
///
/// Rows are kept for one hour past expiry so a callback or verification racing the expiry sees a
/// consistent row, then removed so the tables stay bounded.
[[nodiscard]] auto prune_expired_auth_rows(db::PgTransaction& tx) -> Result<PrunedAuthRows>;

}  // namespace cms::auth
