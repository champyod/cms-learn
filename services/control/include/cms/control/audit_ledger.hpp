#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/control/mutation_context.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::control {

inline constexpr std::size_t AUDIT_HASH_BYTES = 32;
inline constexpr std::size_t AUDIT_SIGNATURE_BYTES = 64;
inline constexpr std::int32_t DEFAULT_AUDIT_PAGE_SIZE = 50;
inline constexpr std::int32_t MAX_AUDIT_PAGE_SIZE = 200;

/// @brief Canonical input fields covered by one entry in the hash-chained audit ledger.
struct AuditEntryFields {
  std::string source_service;
  std::string actor_kind;
  std::string actor_id;
  std::string action;
  std::string target_kind;
  std::string target_id;
  std::string outcome;
  std::string canonical_metadata_json;
  std::string request_id;
};

/// @brief Caller request to append one entry to `audit.audit_log`.
struct AppendAuditInput {
  cms::authz::ActorContext actor;
  std::string verified_mtls_peer_san;
  std::string claimed_source_service;
  std::string action;
  std::string target_kind;
  std::string target_id;
  std::string outcome;
  std::string metadata_json;
  std::string request_id;
  std::string idempotency_key;
};

/// @brief Stored audit entry returned after append.
struct AppendedAuditEntry {
  std::int64_t seq{0};
  std::string recorded_at;
  std::string source_service;
  std::string prev_hash_hex;
  std::string entry_hash_hex;
};

/// @brief Result of verifying the hash chain over a contiguous sequence range.
struct AuditVerifyResult {
  bool valid{false};
  std::int64_t checked_count{0};
  std::int64_t broken_at_seq{0};
  std::string detail;
};

/// @brief Ed25519-signed checkpoint stored in `audit.audit_checkpoints`.
struct AuditCheckpoint {
  std::string checkpoint_id;
  std::int64_t from_seq{0};
  std::int64_t to_seq{0};
  std::string tip_hash_hex;
  std::string ed25519_signature_base64;
  std::string signing_key_id;
  std::string created_at;
};

/// @brief Filter and pagination inputs for listing `audit.audit_log` entries.
struct AuditListFilter {
  std::optional<std::int64_t> from_unix_micros;
  std::optional<std::int64_t> to_unix_micros;
  std::string actor_id;
  std::string action;
  std::string source_service;
  std::string outcome;
  std::int32_t page_size{0};
  std::string page_token;
};

/// @brief One stored audit entry returned by a paginated listing.
struct AuditListedEntry {
  std::int64_t seq{0};
  std::string source_service;
  std::string actor_kind;
  std::string actor_id;
  std::string action;
  std::string target_kind;
  std::string target_id;
  std::string outcome;
  std::string metadata_json;
  std::string prev_hash_hex;
  std::string entry_hash_hex;
  std::string recorded_at;
};

/// @brief One page of audit entries plus opaque continuation token and filtered total.
struct AuditListPage {
  std::vector<AuditListedEntry> entries;
  std::string next_page_token;
  bool has_more{false};
  std::int64_t total{0};
};

/// @brief Redacts sensitive keys recursively inside a JSON object and emits canonical JSON.
/// @param metadata_json Raw JSON object text (empty string treated as `{}`).
/// @return Canonical redacted JSON object text or invalid_argument error.
[[nodiscard]] auto redact_and_canonicalize_audit_metadata(std::string_view metadata_json)
    -> Result<std::string>;

/// @brief Computes deterministic SHA-256 hash chaining `prev_hash` with length-prefixed audit fields.
/// @param prev_hash 32-byte hash of the preceding audit row (all zeroes for genesis).
/// @param fields Canonicalized audit entry fields.
/// @return 32-byte SHA-256 entry hash.
[[nodiscard]] auto compute_audit_entry_hash(
    const std::array<std::uint8_t, AUDIT_HASH_BYTES>& prev_hash, const AuditEntryFields& fields)
    -> std::array<std::uint8_t, AUDIT_HASH_BYTES>;

/// @brief Resolves and enforces `source_service` binding from peer identity.
/// @param actor Authenticated actor context.
/// @param verified_mtls_peer_san SAN verified from the mTLS peer certificate (empty for peer_unix).
/// @param claimed_source_service Optional source_service supplied by the caller.
/// @return Bound source_service string or permission_denied error on mismatch.
[[nodiscard]] auto resolve_audit_source_service(const cms::authz::ActorContext& actor,
                                                std::string_view verified_mtls_peer_san,
                                                std::string_view claimed_source_service)
    -> Result<std::string>;

/// @brief Formats the canonical Ed25519 checkpoint signing message `<from_seq>|<to_seq>|<tip_hash_hex>`.
/// @param from_seq Starting sequence number (> 0).
/// @param to_seq Ending sequence number (>= from_seq).
/// @param tip_hash 32-byte tip hash bytes.
/// @return Canonical message string.
[[nodiscard]] auto format_checkpoint_message(
    std::int64_t from_seq, std::int64_t to_seq,
    const std::array<std::uint8_t, AUDIT_HASH_BYTES>& tip_hash) -> std::string;

/// @brief Verifies an Ed25519 detached signature over `<from_seq>|<to_seq>|<tip_hash_hex>`.
/// @param public_key 32-byte Ed25519 public key.
/// @param from_seq Starting sequence number.
/// @param to_seq Ending sequence number.
/// @param tip_hash 32-byte tip hash bytes.
/// @param signature 64-byte detached Ed25519 signature.
/// @return True when signature is valid for the exact checkpoint tuple.
[[nodiscard]] auto verify_checkpoint_signature(std::span<const std::uint8_t> public_key,
                                               std::int64_t from_seq, std::int64_t to_seq,
                                               const std::array<std::uint8_t, AUDIT_HASH_BYTES>& tip_hash,
                                               std::span<const std::uint8_t> signature) noexcept
    -> bool;

/// @brief Append-only hash-chained audit ledger separating writer and reader/checkpoint pools.
class AuditLedger {
 public:
  /// @brief Constructs an AuditLedger holding least-privilege writer and app pools.
  /// @param audit_writer_pool Pool connected as `cms_control_audit_writer` (INSERT/SELECT on `audit.audit_log`).
  /// @param app_pool Pool connected as `cms_control_app` (SELECT on `audit.audit_log`, INSERT/SELECT on checkpoints).
  AuditLedger(std::shared_ptr<cms::db::PgPool> audit_writer_pool,
              std::shared_ptr<cms::db::PgPool> app_pool);

  /// @brief Appends one entry under the chain advisory lock using `audit_writer_pool`.
  /// @param input Entry fields, verified peer identity, and metadata JSON.
  /// @return Appended sequence number, timestamp, and chained hashes.
  [[nodiscard]] auto append_entry(const AppendAuditInput& input) -> Result<AppendedAuditEntry>;

  /// @brief Verifies hash-chain continuity across `[from_seq, to_seq]` using `app_pool`.
  /// @param from_seq Inclusive start sequence (0 or 1 starts from genesis).
  /// @param to_seq Inclusive end sequence (0 verifies through the latest row).
  /// @return Verification summary naming the first broken sequence when invalid.
  [[nodiscard]] auto verify_chain(std::int64_t from_seq = 0, std::int64_t to_seq = 0) const
      -> Result<AuditVerifyResult>;

  /// @brief Lists audit entries newest-first with exact filters and keyset pagination using `app_pool`.
  /// @param filter Time range (inclusive, Unix microseconds), exact filters, page size, and page token.
  /// @return One page of entries, next page token when more exist, and filtered total count.
  [[nodiscard]] auto list_entries(const AuditListFilter& filter) const -> Result<AuditListPage>;

  /// @brief Signs and persists an Ed25519 checkpoint covering entries through `up_to_seq`.
  /// @param actor Privileged actor holding `audit:read`.
  /// @param signing_keypair Ed25519 keypair used to sign the checkpoint tuple.
  /// @param signing_key_id Non-empty key identifier stored alongside the signature.
  /// @param up_to_seq Inclusive upper sequence (0 uses the latest audit entry).
  /// @return Stored AuditCheckpoint record or error.
  [[nodiscard]] auto create_checkpoint(const cms::authz::ActorContext& actor,
                                       const cms::crypto::Ed25519Keypair& signing_keypair,
                                       std::string_view signing_key_id,
                                       std::int64_t up_to_seq = 0,
                                       const MutationCallContext& context = {})
      -> Result<AuditCheckpoint>;

  /// @brief Counts rows routed to the catch-all `audit.audit_log_default` partition.
  /// @return Row count in `audit.audit_log_default`.
  [[nodiscard]] auto count_default_partition_rows() const -> Result<std::int64_t>;

 private:
  std::shared_ptr<cms::db::PgPool> audit_writer_pool_;
  std::shared_ptr<cms::db::PgPool> app_pool_;
};

}  // namespace cms::control
