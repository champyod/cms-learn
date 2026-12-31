#include <cms/auth/idempotency.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <sodium.h>

namespace cms::auth {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto sha256_hex(std::string_view text) -> Result<std::string> {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  if (crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(text.data()),
                         text.size()) != 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "sha256 failed"));
  }
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const unsigned char byte : digest) {
    const std::uint32_t value = byte;
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto advisory_key(std::string_view name) -> std::int64_t {
  std::array<unsigned char, crypto_generichash_BYTES> digest{};
  if (crypto_generichash(digest.data(), digest.size(),
                         reinterpret_cast<const unsigned char*>(name.data()), name.size(), nullptr,
                         0) != 0) {
    return 0;
  }
  std::uint64_t key = 0;
  for (std::size_t i = 0; i < 8U; ++i) {
    key = (key << 8U) | digest[i];
  }
  return static_cast<std::int64_t>(key);
}

auto validate_scope(std::string_view caller_service, std::string_view rpc_name)
    -> Result<void> {
  if (caller_service.empty() || caller_service.size() > 64 || rpc_name.empty() ||
      rpc_name.size() > 128) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid idempotency caller or rpc name"));
  }
  return {};
}

auto validate_key(std::string_view idempotency_key) -> Result<void> {
  if (idempotency_key.empty() || idempotency_key.size() > MAX_IDEMPOTENCY_KEY_BYTES ||
      idempotency_key.find('\0') != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid idempotency key"));
  }
  return {};
}

auto split_stored(std::string_view stored) -> std::pair<std::string_view, std::string_view> {
  const std::size_t colon = stored.find(':');
  if (colon == std::string_view::npos) {
    return {std::string_view{}, std::string_view{}};
  }
  return {stored.substr(0, colon), stored.substr(colon + 1U)};
}

}  // namespace

auto claim_idempotency(db::PgTransaction& tx, std::string_view caller_service,
                       std::string_view rpc_name, std::string_view idempotency_key,
                       std::string_view digest_input) -> Result<IdempotencyClaim> {
  IdempotencyClaim claim;
  if (idempotency_key.empty()) {
    return claim;
  }
  if (auto valid = validate_scope(caller_service, rpc_name); !valid) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_key(idempotency_key); !valid) {
    return std::unexpected(valid.error());
  }
  claim.caller_service = std::string(caller_service);
  claim.rpc_name = std::string(rpc_name);
  claim.key = std::string(idempotency_key);
  auto fingerprint = sha256_hex(digest_input);
  if (!fingerprint) {
    return std::unexpected(fingerprint.error());
  }
  claim.fingerprint = std::move(*fingerprint);

  const std::string lock_name =
      "idem:" + claim.caller_service + ":" + claim.rpc_name + ":" + claim.key;
  if (auto locked = tx.acquire_advisory_xact_lock(advisory_key(lock_name)); !locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::array<db::PgParam, 3> params{
      db::PgParam::text(caller_service),
      db::PgParam::text(rpc_name),
      db::PgParam::text(idempotency_key),
  };
  constexpr std::string_view select_sql =
      "SELECT response_ref FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at > now()";
  auto res = tx.exec_params(select_sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() > 0) {
    const auto [stored_fingerprint, stored_resource] = split_stored(res->text(0, 0));
    if (stored_fingerprint != claim.fingerprint) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency_key reused with a different request"));
    }
    claim.replay = true;
    claim.resource_id = std::string(stored_resource);
  }
  return claim;
}

auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                        std::string_view resource_id) -> Result<void> {
  if (claim.key.empty() || claim.replay) {
    return {};
  }
  if (resource_id.size() > 512) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "idempotency resource reference too long"));
  }
  const std::array<db::PgParam, 3> key_params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
  };
  constexpr std::string_view delete_sql =
      "DELETE FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at <= now()";
  auto deleted = tx.exec_params(delete_sql, key_params);
  if (!deleted) {
    return std::unexpected(deleted.error());
  }
  const std::string stored = claim.fingerprint + ":" + std::string(resource_id);
  constexpr std::string_view insert_sql =
      "INSERT INTO idempotency_keys"
      " (caller_service, rpc_name, idempotency_key, response_ref, expires_at)"
      " VALUES ($1, $2, $3, $4, now() + make_interval(secs => $5::double precision))";
  const std::array<db::PgParam, 5> params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
      db::PgParam::text(stored),
      db::PgParam::int64(IDEMPOTENCY_TTL_SECONDS),
  };
  auto inserted = tx.exec_params(insert_sql, params);
  if (!inserted) {
    return std::unexpected(inserted.error());
  }
  return {};
}

}  // namespace cms::auth
