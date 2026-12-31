#include "idempotency.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <cms/control/config_store.hpp>
#include <cms/store/garage_keys.hpp>

namespace cms::control::detail {

auto load_idempotency_response(cms::db::PgTransaction& tx, std::string_view caller_service,
                               std::string_view rpc_name, std::string_view idempotency_key)
    -> Result<std::optional<std::string>> {
  if (idempotency_key.empty()) {
    return std::optional<std::string>{std::nullopt};
  }
  const std::array<cms::db::PgParam, 3> params{
      cms::db::PgParam::text(caller_service),
      cms::db::PgParam::text(rpc_name),
      cms::db::PgParam::text(idempotency_key),
  };
  auto res = tx.exec_params(
      "SELECT response_ref FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at > now()",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  if (res->row_count() == 0) {
    return std::optional<std::string>{std::nullopt};
  }
  return std::optional<std::string>{std::string{res->text(0, 0)}};
}

auto store_idempotency_response(cms::db::PgTransaction& tx, std::string_view caller_service,
                                std::string_view rpc_name, std::string_view idempotency_key,
                                std::string_view response_ref) -> Result<void> {
  if (idempotency_key.empty()) {
    return {};
  }
  const std::array<cms::db::PgParam, 3> delete_params{
      cms::db::PgParam::text(caller_service),
      cms::db::PgParam::text(rpc_name),
      cms::db::PgParam::text(idempotency_key),
  };
  auto deleted = tx.exec_params(
      "DELETE FROM idempotency_keys"
      " WHERE caller_service = $1 AND rpc_name = $2 AND idempotency_key = $3"
      "   AND expires_at <= now()",
      delete_params);
  if (!deleted.has_value()) {
    return std::unexpected(deleted.error());
  }
  const std::array<cms::db::PgParam, 5> params{
      cms::db::PgParam::text(caller_service),
      cms::db::PgParam::text(rpc_name),
      cms::db::PgParam::text(idempotency_key),
      cms::db::PgParam::text(response_ref),
      cms::db::PgParam::int64(DEFAULT_IDEMPOTENCY_TTL_HOURS),
  };
  auto res = tx.exec_params(
      "INSERT INTO idempotency_keys ("
      "  caller_service, rpc_name, idempotency_key, response_ref, expires_at"
      ") VALUES ($1, $2, $3, $4, now() + make_interval(hours => $5::int))",
      params);
  if (!res.has_value()) {
    return std::unexpected(res.error());
  }
  return {};
}

auto lock_idempotency_key(cms::db::PgTransaction& tx, std::string_view caller_service,
                          std::string_view rpc_name, std::string_view idempotency_key)
    -> Result<void> {
  if (idempotency_key.empty()) {
    return {};
  }
  const std::array<cms::db::PgParam, 1> params{
      cms::db::PgParam::text("cms_control.idempotency." + std::string{caller_service} + "." +
                             std::string{rpc_name} + "." + std::string{idempotency_key}),
  };
  return tx.exec_params("SELECT pg_advisory_xact_lock(hashtext($1::text))", params).and_then(
      [](const cms::db::PgResult&) -> Result<void> { return {}; });
}

auto fingerprint_fields(std::span<const std::string_view> fields) -> std::string {
  std::string encoded;
  for (const std::string_view field : fields) {
    const auto size = static_cast<std::uint64_t>(field.size());
    for (std::size_t i = 0; i < 8; ++i) {
      encoded.push_back(static_cast<char>((size >> (i * 8U)) & 0xFFU));
    }
    encoded.append(field);
  }
  return cms::store::sha256_hex(encoded);
}

}  // namespace cms::control::detail

namespace cms::control {

auto prune_expired_idempotency_keys(const std::shared_ptr<cms::db::PgPool>& pool)
    -> Result<std::int64_t> {
  if (!pool) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "idempotency prune pool is null"));
  }
  auto conn = pool->acquire();
  if (!conn.has_value()) {
    return std::unexpected(conn.error());
  }
  auto deleted = conn->exec_params("DELETE FROM idempotency_keys WHERE expires_at <= now()", {});
  if (!deleted.has_value()) {
    return std::unexpected(deleted.error());
  }
  return deleted->affected_rows();
}

}  // namespace cms::control
