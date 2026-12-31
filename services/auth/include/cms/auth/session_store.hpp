#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

inline constexpr std::string_view SESSION_COOKIE_NAME = "__Host-cms_session";
inline constexpr std::size_t SESSION_TOKEN_BYTES = 32;
inline constexpr std::size_t SESSION_HASH_BYTES = 32;
inline constexpr std::int64_t MIN_SILENT_ROTATION_SECONDS = 900;
inline constexpr std::int64_t MAX_SILENT_ROTATION_SECONDS = 1800;
inline constexpr std::int64_t DEFAULT_SILENT_ROTATION_SECONDS = 1200;
inline constexpr std::int64_t DEFAULT_GRACE_WINDOW_SECONDS = 10;
inline constexpr std::int64_t MIN_STEP_UP_TTL_SECONDS = 600;
inline constexpr std::int64_t MAX_STEP_UP_TTL_SECONDS = 900;
inline constexpr std::int64_t DEFAULT_STEP_UP_TTL_SECONDS = 900;
inline constexpr std::int64_t DEFAULT_SESSION_TTL_SECONDS = 86400;
inline constexpr std::string_view SESSION_THEFT_EVENT_SUBJECT = "cms.domain.auth.session_theft";
inline constexpr std::string_view SESSION_THEFT_PROTO_TYPE = "cms.v1.SessionTheftDetectedEvent";

/// @brief Configurable timings for Layer 1 opaque browser sessions.
struct SessionConfig {
  std::int64_t session_ttl_seconds{DEFAULT_SESSION_TTL_SECONDS};
  std::int64_t silent_rotation_seconds{DEFAULT_SILENT_ROTATION_SECONDS};
  std::int64_t grace_window_seconds{DEFAULT_GRACE_WINDOW_SECONDS};
  std::int64_t step_up_ttl_seconds{DEFAULT_STEP_UP_TTL_SECONDS};

  /// @brief Validates all session timing bounds.
  /// @return Success or invalid_argument naming every malformed field.
  [[nodiscard]] auto validate() const -> Result<void>;
};

/// @brief Public session context returned to callers; intentionally omits csrf_token_hash.
struct SessionContext {
  std::string session_id;
  std::string family_id;
  std::string principal_id;
  authz::ActorKind actor_kind{authz::ActorKind::unspecified};
  authz::CapabilityMask effective_caps;
  std::int64_t expires_at_epoch{0};
  std::optional<std::int64_t> step_up_expires_at_epoch;
  bool rotation_recommended{false};
  bool theft_detected{false};
};

/// @brief Newly issued opaque session credentials returned exactly once at creation or rotation.
struct IssuedSession {
  std::string opaque_session_token;
  std::string csrf_token;
  SessionContext session;
};

/// @brief Inputs evaluated by the layered CSRF verifier.
struct CsrfCheckInput {
  bool is_state_changing{false};
  std::string_view sec_fetch_site;
  std::string_view origin;
  std::string_view expected_origin;
  std::string_view provided_csrf_token;
  std::span<const std::uint8_t> expected_csrf_token_hash;
};

/// @brief Result of verifying an opaque browser session.
struct VerifySessionResult {
  bool valid{false};
  bool grace_window_hit{false};
  bool theft_detected{false};
  SessionContext session;
  std::string failure_reason;
};

/// @brief Result of rotating an opaque browser session.
struct RotateSessionResult {
  std::string opaque_session_token;
  std::string csrf_token;
  SessionContext session;
  bool grace_window_hit{false};
  bool theft_detected{false};
};

/// @brief Formats the hardened __Host- browser session Set-Cookie value.
/// @param opaque_session_token Base64url opaque session token without delimiters or whitespace.
/// @param max_age_seconds Non-negative cookie Max-Age in seconds.
/// @return Formatted Set-Cookie attribute string or invalid_argument error.
[[nodiscard]] auto format_session_cookie(std::string_view opaque_session_token,
                                         std::int64_t max_age_seconds) -> Result<std::string>;

/// @brief Formats a Set-Cookie header that clears the __Host- browser session cookie.
/// @return Formatted clearing Set-Cookie attribute string.
[[nodiscard]] auto format_clear_session_cookie() -> std::string;

/// @brief Verifies Fetch Metadata (with Origin fallback) and constant-time Synchronizer Token.
/// @param input Request headers, expected origin, and expected CSRF token hash.
/// @return Success when permitted or permission_denied error.
[[nodiscard]] auto verify_csrf(const CsrfCheckInput& input) -> Result<void>;

/// @brief Creates a new browser_sessions row for an active principal.
/// @param tx Active cms_auth database transaction.
/// @param principal_id Active principal UUID text.
/// @param user_agent Client User-Agent string.
/// @param client_ip Optional IPv4/IPv6 text stored in inet column.
/// @param config Session timing configuration.
/// @return Newly issued opaque session token, CSRF token, and SessionContext.
[[nodiscard]] auto create_session(db::PgTransaction& tx, std::string_view principal_id,
                                  std::string_view user_agent,
                                  std::optional<std::string_view> client_ip = std::nullopt,
                                  const SessionConfig& config = {}) -> Result<IssuedSession>;

/// @brief Verifies an opaque browser session, enforcing CSRF and family-wide reuse theft detection.
/// @param tx Active cms_auth database transaction (caller must commit when theft_detected is true).
/// @param opaque_session_token Plaintext opaque session cookie value.
/// @param csrf_input Layered CSRF check parameters (expected_csrf_token_hash is populated internally).
/// @param config Session timing configuration.
/// @param request_id Optional correlation request ID propagated into theft outbox events.
/// @param traceparent Optional W3C traceparent propagated into theft outbox events.
/// @return Verification result; never exposes csrf_token_hash.
[[nodiscard]] auto verify_session(db::PgTransaction& tx, std::string_view opaque_session_token,
                                  const CsrfCheckInput& csrf_input,
                                  const SessionConfig& config = {},
                                  std::string_view request_id = "",
                                  std::string_view traceparent = "") -> Result<VerifySessionResult>;

/// @brief Atomically rotates a session with a multi-tab grace window and reuse theft detection.
/// @param tx Active cms_auth database transaction (caller must commit when theft_detected is true).
/// @param opaque_session_token Current opaque session token.
/// @param privilege_change True on authentication or privilege level changes.
/// @param user_agent Client User-Agent string.
/// @param client_ip Optional IPv4/IPv6 text stored in inet column.
/// @param config Session timing configuration.
/// @param request_id Optional correlation request ID propagated into theft outbox events.
/// @param traceparent Optional W3C traceparent propagated into theft outbox events.
/// @return Rotation outcome indicating new tokens, grace_window_hit, or theft_detected.
[[nodiscard]] auto rotate_session(db::PgTransaction& tx, std::string_view opaque_session_token,
                                  bool privilege_change, std::string_view user_agent,
                                  std::optional<std::string_view> client_ip = std::nullopt,
                                  const SessionConfig& config = {},
                                  std::string_view request_id = "",
                                  std::string_view traceparent = "") -> Result<RotateSessionResult>;

/// @brief Revokes a single session row or every active row in its lineage family.
/// @param tx Active cms_auth database transaction.
/// @param session_id Target browser_sessions.id UUID text.
/// @param revoke_entire_family True to revoke the entire family_id lineage.
/// @param reason Non-empty revocation reason text.
/// @return Number of revoked rows or error.
[[nodiscard]] auto revoke_session(db::PgTransaction& tx, std::string_view session_id,
                                  bool revoke_entire_family,
                                  std::string_view reason = "user_logout") -> Result<std::int32_t>;

/// @brief Grants 10-15 minute admin step-up elevation on an active, unrotated session.
/// @param tx Active cms_auth database transaction.
/// @param session_id Active browser_sessions.id UUID text.
/// @param ttl_seconds Elevation duration in [MIN_STEP_UP_TTL_SECONDS, MAX_STEP_UP_TTL_SECONDS].
/// @return Resulting step_up_expires_at Unix epoch seconds or error.
[[nodiscard]] auto elevate_step_up(db::PgTransaction& tx, std::string_view session_id,
                                   std::int64_t ttl_seconds = DEFAULT_STEP_UP_TTL_SECONDS)
    -> Result<std::int64_t>;

/// @brief Result of granting step-up while rotating the session credentials in place.
struct ElevateStepUpResult {
  std::string rotated_session_token;
  std::string rotated_csrf_token;
  SessionContext session;
};

/// @brief Grants step-up and rotates token/csrf for the active unrotated session identified by id.
/// @param tx Active cms_auth database transaction.
/// @param session_id Active browser_sessions.id UUID text.
/// @param ttl_seconds Elevation duration in [MIN_STEP_UP_TTL_SECONDS, MAX_STEP_UP_TTL_SECONDS].
/// @param user_agent Client User-Agent recorded on the rotated session row.
/// @param client_ip Optional IPv4/IPv6 text recorded on the rotated session row.
/// @return Newly issued opaque token, CSRF token, and populated session context or error.
[[nodiscard]] auto elevate_step_up_rotated(db::PgTransaction& tx, std::string_view session_id,
                                           std::int64_t ttl_seconds = DEFAULT_STEP_UP_TTL_SECONDS,
                                           std::string_view user_agent = "",
                                           std::optional<std::string_view> client_ip = std::nullopt)
    -> Result<ElevateStepUpResult>;

}  // namespace cms::auth
