#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include <cms/authz/policy.hpp>
#include <cms/control/mutation_context.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::control {

inline constexpr std::string_view CIPHER_ALGORITHM_XCHACHA20 = "XChaCha20-Poly1305";

/// @brief Non-secret metadata returned when sealing or querying a secret record.
struct SealedSecretMeta {
  std::string secret_key;
  std::int32_t key_version{0};
  std::string master_key_id;
  std::string updated_at;
};

/// @brief Summary returned after atomically re-wrapping all sealed secrets under a rotated key ring.
struct RotateSealResult {
  std::string active_master_key_id;
  std::int32_t rewrapped_secret_count{0};
};

/// @brief Validates a logical secret key name (non-empty, safe charset, no '|' or null bytes).
/// @param secret_key Candidate secret identifier.
/// @return Success or invalid_argument error.
[[nodiscard]] auto validate_secret_key(std::string_view secret_key) -> Result<void>;

/// @brief Envelope-encrypted secret store over `sealed_secrets` using XChaCha20-Poly1305.
class SecretStore {
 public:
  /// @brief Constructs a SecretStore using `cms_control_app` pool and an initial master key ring.
  /// @param app_pool Live PostgreSQL connection pool for `cms_control`.
  /// @param initial_ring Dual-key ring providing the active primary master key.
  SecretStore(std::shared_ptr<cms::db::PgPool> app_pool, cms::crypto::MasterKeyRing initial_ring);

  /// @brief Seals and upserts a secret value, incrementing `key_version` on update.
  /// @param actor Privileged actor holding `settings:secret_write`.
  /// @param secret_key Logical secret name.
  /// @param plaintext Secret plaintext bytes (never logged or echoed in errors).
  /// @param reason Non-empty audit reason.
  /// @return Stored non-secret metadata or error.
  [[nodiscard]] auto put_secret(const cms::authz::ActorContext& actor, std::string_view secret_key,
                                std::string_view plaintext, std::string_view reason,
                                const MutationCallContext& context = {})
      -> Result<SealedSecretMeta>;

  /// @brief Fetches and decrypts a sealed secret verifying canonical AAD metadata.
  /// @param actor Authorized actor (`peer_unix`, step-up `admin`, or `service` holding `settings:secret_write`).
  /// @param secret_key Logical secret name.
  /// @return Decrypted plaintext string or error without exposing secret material.
  [[nodiscard]] auto get_secret(const cms::authz::ActorContext& actor, std::string_view secret_key) const
      -> Result<std::string>;

  /// @brief Fetches non-secret metadata for a stored secret row.
  /// @param secret_key Logical secret name.
  /// @return Stored metadata or not_found error.
  [[nodiscard]] auto get_secret_metadata(std::string_view secret_key) const
      -> Result<SealedSecretMeta>;

  /// @brief Atomically re-wraps every row in `sealed_secrets` under `new_ring.primary()` in one transaction.
  /// @param actor Privileged actor holding `settings:secret_write`.
  /// @param new_ring Ring holding the new primary key and previous key needed to unwrap existing DEKs.
  /// @param reason Non-empty rotation reason.
  /// @return Active master key id and count of re-wrapped secrets.
  [[nodiscard]] auto rotate_seal_key(const cms::authz::ActorContext& actor,
                                     const cms::crypto::MasterKeyRing& new_ring,
                                     std::string_view reason,
                                     const MutationCallContext& context = {})
      -> Result<RotateSealResult>;

  /// @brief Returns the identifier of the currently loaded primary master key.
  /// @return Active master key identifier copy.
  [[nodiscard]] auto active_master_key_id() const -> std::string;

 private:
  std::shared_ptr<cms::db::PgPool> app_pool_;
  mutable std::mutex sealer_mutex_;
  cms::crypto::EnvelopeSealer sealer_;
};

}  // namespace cms::control
