#include "oidc_jwk.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/params.h>

#include <cms/auth/base64url.hpp>
#include <cms/auth/json_lite.hpp>

namespace cms::auth {
namespace {

struct BnDeleter {
  void operator()(BIGNUM* p) const noexcept { BN_free(p); }
};
struct ParamBldDeleter {
  void operator()(OSSL_PARAM_BLD* p) const noexcept { OSSL_PARAM_BLD_free(p); }
};
struct ParamDeleter {
  void operator()(OSSL_PARAM* p) const noexcept { OSSL_PARAM_free(p); }
};
struct PkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* p) const noexcept { EVP_PKEY_CTX_free(p); }
};
struct PkeyDeleter {
  void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};
struct MdCtxDeleter {
  void operator()(EVP_MD_CTX* p) const noexcept { EVP_MD_CTX_free(p); }
};
struct EcdsaSigDeleter {
  void operator()(ECDSA_SIG* p) const noexcept { ECDSA_SIG_free(p); }
};

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

auto b64_field(const JsonValue& obj, std::string_view key, std::size_t max_len)
    -> Result<std::vector<std::uint8_t>> {
  auto text = obj.string_at(key);
  if (!text) {
    return std::unexpected(invalid("JWK missing base64url member"));
  }
  auto raw = decode_b64url(*text);
  if (!raw || raw->empty() || raw->size() > max_len) {
    return std::unexpected(invalid("JWK member malformed"));
  }
  return raw;
}

auto parse_single_key(const JsonValue& item) -> Result<std::optional<JwkPublicKey>> {
  if (!item.is_object()) {
    return std::unexpected(invalid("JWKS key entry must be an object"));
  }
  if (const auto* use = item.find("use"); use != nullptr && use->is_string() &&
      use->string_value != "sig") {
    return std::optional<JwkPublicKey>{};
  }
  auto kty = item.string_at("kty");
  if (!kty) {
    return std::unexpected(kty.error());
  }
  JwkPublicKey key;
  key.kty = *kty;
  if (const auto* kid = item.find("kid"); kid != nullptr && kid->is_string()) {
    key.kid = kid->string_value;
  }
  if (const auto* alg = item.find("alg"); alg != nullptr && alg->is_string()) {
    key.alg = alg->string_value;
  }
  if (const auto* crv = item.find("crv"); crv != nullptr && crv->is_string()) {
    key.crv = crv->string_value;
  }
  if (key.kty == "RSA") {
    auto n = b64_field(item, "n", 1024);
    auto e = b64_field(item, "e", 16);
    if (!n || !e) {
      return std::unexpected(invalid("RSA JWK missing modulus or exponent"));
    }
    key.rsa_n = std::move(*n);
    key.rsa_e = std::move(*e);
    return std::optional<JwkPublicKey>{std::move(key)};
  }
  if (key.kty == "EC") {
    if (key.crv != "P-256") {
      return std::optional<JwkPublicKey>{};
    }
    auto x = b64_field(item, "x", 32);
    auto y = b64_field(item, "y", 32);
    if (!x || !y || x->size() != 32 || y->size() != 32) {
      return std::unexpected(invalid("EC JWK coordinates malformed"));
    }
    key.ec_x = std::move(*x);
    key.ec_y = std::move(*y);
    return std::optional<JwkPublicKey>{std::move(key)};
  }
  if (key.kty == "OKP") {
    if (key.crv != "Ed25519") {
      return std::optional<JwkPublicKey>{};
    }
    auto x = b64_field(item, "x", 32);
    if (!x || x->size() != 32) {
      return std::unexpected(invalid("OKP JWK public key malformed"));
    }
    key.okp_x = std::move(*x);
    return std::optional<JwkPublicKey>{std::move(key)};
  }
  return std::optional<JwkPublicKey>{};
}

auto build_rsa_key(const JwkPublicKey& key) -> Result<std::unique_ptr<EVP_PKEY, PkeyDeleter>> {
  std::unique_ptr<BIGNUM, BnDeleter> n(BN_bin2bn(key.rsa_n.data(), static_cast<int>(key.rsa_n.size()), nullptr));
  std::unique_ptr<BIGNUM, BnDeleter> e(BN_bin2bn(key.rsa_e.data(), static_cast<int>(key.rsa_e.size()), nullptr));
  if (!n || !e) {
    return std::unexpected(invalid("failed to parse RSA JWK numbers"));
  }
  std::unique_ptr<OSSL_PARAM_BLD, ParamBldDeleter> bld(OSSL_PARAM_BLD_new());
  if (!bld || OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
      OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to build RSA params"));
  }
  std::unique_ptr<OSSL_PARAM, ParamDeleter> params(OSSL_PARAM_BLD_to_param(bld.get()));
  std::unique_ptr<EVP_PKEY_CTX, PkeyCtxDeleter> ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr));
  EVP_PKEY* raw = nullptr;
  if (!params || !ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1 ||
      EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) != 1 || raw == nullptr) {
    return std::unexpected(invalid("failed to load RSA JWK public key"));
  }
  return std::unique_ptr<EVP_PKEY, PkeyDeleter>(raw);
}

auto build_ec_key(const JwkPublicKey& key) -> Result<std::unique_ptr<EVP_PKEY, PkeyDeleter>> {
  std::array<std::uint8_t, 65> point{};
  point[0] = 0x04U;
  std::copy(key.ec_x.begin(), key.ec_x.end(), point.begin() + 1);
  std::copy(key.ec_y.begin(), key.ec_y.end(), point.begin() + 33);
  std::unique_ptr<OSSL_PARAM_BLD, ParamBldDeleter> bld(OSSL_PARAM_BLD_new());
  if (!bld ||
      OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) != 1 ||
      OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(),
                                       point.size()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to build EC params"));
  }
  std::unique_ptr<OSSL_PARAM, ParamDeleter> params(OSSL_PARAM_BLD_to_param(bld.get()));
  std::unique_ptr<EVP_PKEY_CTX, PkeyCtxDeleter> ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  EVP_PKEY* raw = nullptr;
  if (!params || !ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1 ||
      EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) != 1 || raw == nullptr) {
    return std::unexpected(invalid("failed to load EC JWK public key"));
  }
  return std::unique_ptr<EVP_PKEY, PkeyDeleter>(raw);
}

auto convert_ecdsa_signature(std::span<const std::uint8_t> raw) -> Result<std::vector<std::uint8_t>> {
  if (raw.size() != 64) {
    return std::unexpected(invalid("ES256 signature must be 64 bytes"));
  }
  std::unique_ptr<ECDSA_SIG, EcdsaSigDeleter> sig(ECDSA_SIG_new());
  std::unique_ptr<BIGNUM, BnDeleter> r(BN_bin2bn(raw.data(), 32, nullptr));
  std::unique_ptr<BIGNUM, BnDeleter> s(BN_bin2bn(raw.data() + 32, 32, nullptr));
  if (!sig || !r || !s) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to convert ECDSA signature"));
  }
  BIGNUM* raw_r = r.release();
  BIGNUM* raw_s = s.release();
  if (ECDSA_SIG_set0(sig.get(), raw_r, raw_s) != 1) {
    BN_free(raw_r);
    BN_free(raw_s);
    return std::unexpected(Error::make(ErrorCode::internal, "failed to convert ECDSA signature"));
  }
  const int len = i2d_ECDSA_SIG(sig.get(), nullptr);
  if (len <= 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to size ECDSA signature"));
  }
  std::vector<std::uint8_t> der(static_cast<std::size_t>(len));
  unsigned char* ptr = der.data();
  if (i2d_ECDSA_SIG(sig.get(), &ptr) != len) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to encode ECDSA signature"));
  }
  return der;
}

auto verify_with_pkey(EVP_PKEY* pkey, const EVP_MD* md, std::span<const std::uint8_t> input,
                      std::span<const std::uint8_t> signature) -> Result<void> {
  std::unique_ptr<EVP_MD_CTX, MdCtxDeleter> ctx(EVP_MD_CTX_new());
  if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, md, nullptr, pkey) != 1 ||
      EVP_DigestVerify(ctx.get(), signature.data(), signature.size(), input.data(), input.size()) !=
          1) {
    return std::unexpected(invalid("JWT signature verification failed"));
  }
  return {};
}

auto resolve_alg(const JwkPublicKey& key, std::string_view alg) -> bool {
  if (!key.alg.empty() && key.alg != alg) {
    return false;
  }
  if (alg == "RS256") {
    return key.kty == "RSA";
  }
  if (alg == "ES256") {
    return key.kty == "EC" && key.crv == "P-256";
  }
  if (alg == "EdDSA") {
    return key.kty == "OKP" && key.crv == "Ed25519";
  }
  return false;
}

}  // namespace

auto parse_jwks_document(std::string_view json) -> Result<std::vector<JwkPublicKey>> {
  auto root = parse_json(json);
  if (!root || !root->is_object()) {
    return std::unexpected(invalid("JWKS document must be a JSON object"));
  }
  const auto* keys = root->find("keys");
  if (keys == nullptr || !keys->is_array() || keys->array_value.empty() ||
      keys->array_value.size() > 64) {
    return std::unexpected(invalid("JWKS document missing keys array"));
  }
  std::vector<JwkPublicKey> out;
  for (const auto& item : keys->array_value) {
    auto parsed = parse_single_key(item);
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    if (parsed->has_value()) {
      out.push_back(std::move(**parsed));
    }
  }
  if (out.empty()) {
    return std::unexpected(invalid("JWKS document has no supported verification keys"));
  }
  return out;
}

auto verify_jwk_signature(const JwkPublicKey& key, std::string_view alg,
                          std::span<const std::uint8_t> signing_input,
                          std::span<const std::uint8_t> signature) -> Result<void> {
  if (!resolve_alg(key, alg)) {
    return std::unexpected(invalid("JWT alg does not match selected JWK"));
  }
  if (alg == "RS256") {
    auto pkey = build_rsa_key(key);
    if (!pkey) {
      return std::unexpected(pkey.error());
    }
    return verify_with_pkey(pkey->get(), EVP_sha256(), signing_input, signature);
  }
  if (alg == "ES256") {
    auto pkey = build_ec_key(key);
    if (!pkey) {
      return std::unexpected(pkey.error());
    }
    auto der = convert_ecdsa_signature(signature);
    if (!der) {
      return std::unexpected(der.error());
    }
    return verify_with_pkey(pkey->get(), EVP_sha256(), signing_input, *der);
  }
  std::unique_ptr<EVP_PKEY, PkeyDeleter> pkey(
      EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key.okp_x.data(), key.okp_x.size()));
  if (!pkey) {
    return std::unexpected(invalid("failed to load Ed25519 JWK public key"));
  }
  return verify_with_pkey(pkey.get(), nullptr, signing_input, signature);
}

}  // namespace cms::auth
