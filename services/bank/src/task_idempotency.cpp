#include "task_idempotency.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <sodium.h>

#include <cms/db/pg_pool.hpp>

namespace cms::bank::detail {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto hex_encode(std::span<const unsigned char> bytes) -> std::string {
  std::string out;
  out.reserve(bytes.size() * 2U);
  for (const unsigned char byte : bytes) {
    const auto value = static_cast<unsigned int>(byte);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto sha256_hex(std::string_view text) -> Result<std::string> {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  if (crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(text.data()),
                         text.size()) != 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "sha256 failed"));
  }
  return hex_encode(digest);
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

auto read_fingerprint(std::string_view stored) -> std::string_view {
  const std::size_t colon = stored.find(':');
  return colon == std::string_view::npos ? std::string_view{} : stored.substr(0, colon);
}

auto read_resource_id(std::string_view stored) -> std::string {
  const std::size_t colon = stored.find(':');
  if (colon == std::string_view::npos) {
    return {};
  }
  return std::string{stored.substr(colon + 1U)};
}

}  // namespace

auto claim_idempotency(db::PgTransaction& tx, const authz::ActorContext& actor,
                       std::string_view rpc_name, std::string_view idempotency_key,
                       std::string_view digest_input) -> Result<IdempotencyClaim> {
  IdempotencyClaim claim;
  if (idempotency_key.empty()) {
    return claim;
  }
  if (idempotency_key.size() > MAX_IDEMPOTENCY_KEY_BYTES ||
      idempotency_key.find('\0') != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid idempotency_key"));
  }
  claim.key = std::string{idempotency_key};
  claim.rpc_name = std::string{rpc_name};
  claim.caller_service = actor.service_name.empty() ? actor.principal_id : actor.service_name;
  auto fingerprint = sha256_hex(digest_input);
  if (!fingerprint.has_value()) {
    return std::unexpected(fingerprint.error());
  }
  claim.fingerprint = std::move(*fingerprint);

  const std::string lock_name =
      "idem:" + claim.caller_service + ":" + claim.rpc_name + ":" + claim.key;
  if (auto locked = tx.acquire_advisory_xact_lock(advisory_key(lock_name)); !locked.has_value()) {
    return std::unexpected(locked.error());
  }

  const std::array<db::PgParam, 3> params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
  };
  auto res = tx.exec_params(
      "SELECT response_ref FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at > now()",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() > 0) {
    const std::string_view stored = res->text(0, 0);
    if (read_fingerprint(stored) != claim.fingerprint) {
      return std::unexpected(
          Error::make(ErrorCode::conflict, "idempotency_key reused with a different request"));
    }
    claim.is_replay = true;
    claim.resource_id = read_resource_id(stored);
  }
  return claim;
}

auto finish_idempotency(db::PgTransaction& tx, const IdempotencyClaim& claim,
                        std::string_view resource_id) -> Result<void> {
  if (claim.key.empty() || claim.is_replay) {
    return {};
  }
  const std::array<db::PgParam, 3> delete_params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
  };
  auto deleted = tx.exec_params(
      "DELETE FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at <= now()",
      delete_params);
  if (!deleted.has_value()) {
    return std::unexpected(deleted.error());
  }
  const std::string stored = claim.fingerprint + ":" + std::string{resource_id};
  const std::array<db::PgParam, 5> params{
      db::PgParam::text(claim.caller_service),
      db::PgParam::text(claim.rpc_name),
      db::PgParam::text(claim.key),
      db::PgParam::text(stored),
      db::PgParam::int64(IDEMPOTENCY_TTL_HOURS),
  };
  auto inserted = tx.exec_params(
      "INSERT INTO idempotency_keys ("
      "  caller_service, rpc_name, idempotency_key, response_ref, expires_at"
      ") VALUES ($1, $2, $3, $4, now() + make_interval(hours => $5::int))",
      params);
  if (!inserted.has_value()) {
    return std::unexpected(inserted.error());
  }
  return {};
}

}  // namespace cms::bank::detail
