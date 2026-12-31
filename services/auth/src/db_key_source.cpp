#include <cms/auth/auth_grpc_service.hpp>

#include <algorithm>
#include <array>

#include <cms/auth/base64url.hpp>
#include <cms/auth/json_lite.hpp>

namespace cms::auth {
namespace {

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

}  // namespace

DbAssertionKeySource::DbAssertionKeySource(std::shared_ptr<db::PgPool> pool)
    : pool_(std::move(pool)) {}

auto DbAssertionKeySource::load_key(std::string_view kid)
    -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> {
  auto conn = pool_->acquire();
  if (!conn) {
    return std::unexpected(conn.error());
  }
  constexpr std::string_view sql = "SELECT public_jwk::text FROM signing_keys WHERE kid = $1";
  const std::array<db::PgParam, 1> params{db::PgParam::text(kid)};
  auto res = conn->exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(invalid("unknown assertion signing kid"));
  }
  auto jwk = parse_json(res->text(0, 0));
  if (!jwk || !jwk->is_object()) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt signing key JWK"));
  }
  auto kty = jwk->string_at("kty");
  auto crv = jwk->string_at("crv");
  auto x = jwk->string_at("x");
  if (!kty || *kty != "OKP" || !crv || *crv != "Ed25519" || !x) {
    return std::unexpected(Error::make(ErrorCode::internal, "signing key JWK is not Ed25519"));
  }
  auto raw = decode_b64url(*x);
  if (!raw || raw->size() != crypto::ED25519_PUBLIC_KEY_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "signing key JWK x malformed"));
  }
  std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES> out{};
  std::copy(raw->begin(), raw->end(), out.begin());
  return out;
}

auto DbAssertionKeySource::public_key_for(std::string_view kid)
    -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> {
  if (kid.empty() || kid.size() > 128) {
    return std::unexpected(invalid("malformed assertion kid"));
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cache_.find(kid);
    if (it != cache_.end()) {
      return it->second;
    }
  }
  auto loaded = load_key(kid);
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  std::lock_guard<std::mutex> lock(mutex_);
  cache_.emplace(std::string(kid), *loaded);
  return *loaded;
}

}  // namespace cms::auth
