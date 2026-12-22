#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <sodium.h>

#include <cms/auth/api_credentials.hpp>
#include <cms/auth/oidc_paseto.hpp>
#include <cms/auth/password_mfa.hpp>
#include <cms/auth/session_store.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
  }
}

struct EvpPkeyDeleter {
  void operator()(EVP_PKEY* ptr) const noexcept { EVP_PKEY_free(ptr); }
};

struct EvpPkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* ptr) const noexcept { EVP_PKEY_CTX_free(ptr); }
};

struct EvpMdCtxDeleter {
  void operator()(EVP_MD_CTX* ptr) const noexcept { EVP_MD_CTX_free(ptr); }
};

struct BnDeleter {
  void operator()(BIGNUM* ptr) const noexcept { BN_free(ptr); }
};

auto b64url(std::span<const std::uint8_t> bytes) -> std::string {
  constexpr int variant = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
  std::string out(sodium_base64_encoded_len(bytes.size(), variant), '\0');
  const auto* written =
      sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(), variant);
  assert(written != nullptr);
  out.resize(std::string_view{written}.size());
  return out;
}

auto sha256_bytes(std::string_view input) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> out{};
  crypto_hash_sha256(out.data(), reinterpret_cast<const unsigned char*>(input.data()),
                     input.size());
  return out;
}

auto make_authenticator_data(std::string_view rp_id, std::uint8_t flags, std::uint32_t sign_count)
    -> std::vector<std::uint8_t> {
  const auto rp_hash = sha256_bytes(rp_id);
  std::vector<std::uint8_t> out(rp_hash.begin(), rp_hash.end());
  out.push_back(flags);
  out.push_back(static_cast<std::uint8_t>((sign_count >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((sign_count >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((sign_count >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(sign_count & 0xFFU));
  return out;
}

auto make_client_data(std::string_view type, std::span<const std::uint8_t> challenge,
                      std::string_view origin) -> std::string {
  return "{\"type\":\"" + std::string(type) + "\",\"challenge\":\"" + b64url(challenge) +
         "\",\"origin\":\"" + std::string(origin) + "\"}";
}

auto generate_p256_key()
    -> std::pair<std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>, std::vector<std::uint8_t>> {
  std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter> ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  assert(ctx != nullptr);
  assert(EVP_PKEY_keygen_init(ctx.get()) == 1);
  assert(EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx.get(), NID_X9_62_prime256v1) == 1);
  EVP_PKEY* raw = nullptr;
  assert(EVP_PKEY_generate(ctx.get(), &raw) == 1 && raw != nullptr);
  std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(raw);

  BIGNUM* raw_x = nullptr;
  BIGNUM* raw_y = nullptr;
  assert(EVP_PKEY_get_bn_param(pkey.get(), "qx", &raw_x) == 1);
  assert(EVP_PKEY_get_bn_param(pkey.get(), "qy", &raw_y) == 1);
  std::unique_ptr<BIGNUM, BnDeleter> bx(raw_x);
  std::unique_ptr<BIGNUM, BnDeleter> by(raw_y);

  std::array<std::uint8_t, 32> x{};
  std::array<std::uint8_t, 32> y{};
  assert(BN_bn2binpad(bx.get(), x.data(), static_cast<int>(x.size())) == 32);
  assert(BN_bn2binpad(by.get(), y.data(), static_cast<int>(y.size())) == 32);

  auto cose = cms::auth::encode_cose_es256_public_key(x, y);
  assert(cose.has_value());
  return {std::move(pkey), std::move(*cose)};
}

auto sign_p256(EVP_PKEY* pkey, std::span<const std::uint8_t> data) -> std::vector<std::uint8_t> {
  std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> ctx(EVP_MD_CTX_new());
  assert(ctx != nullptr);
  assert(EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey) == 1);
  std::size_t sig_len = 0;
  assert(EVP_DigestSign(ctx.get(), nullptr, &sig_len, data.data(), data.size()) == 1);
  std::vector<std::uint8_t> sig(sig_len);
  assert(EVP_DigestSign(ctx.get(), sig.data(), &sig_len, data.data(), data.size()) == 1);
  sig.resize(sig_len);
  return sig;
}

auto build_sealer() -> cms::crypto::EnvelopeSealer {
  std::array<std::uint8_t, cms::crypto::MASTER_KEY_BYTES> key_bytes{};
  for (std::size_t i = 0; i < key_bytes.size(); ++i) {
    key_bytes[i] = static_cast<std::uint8_t>(0x30U + i);
  }
  auto master = cms::crypto::MasterKey::from_bytes("mk-test-1", key_bytes);
  assert(master.has_value());
  auto ring = cms::crypto::MasterKeyRing::create(*master);
  assert(ring.has_value());
  return cms::crypto::EnvelopeSealer(*ring);
}

void test_argon2id() {
  const auto hashed = cms::auth::hash_password("correct-horse-battery");
  expect(hashed.has_value(), "Argon2id hashes valid 21-char password");
  if (hashed) {
    expect(hashed->starts_with("$argon2id$"), "hash uses Argon2id prefix");
    expect(cms::auth::verify_password(*hashed, "correct-horse-battery"),
           "Argon2id verifies matching password");
    expect(!cms::auth::verify_password(*hashed, "wrong-horse-battery!!"),
           "Argon2id rejects wrong password");
    expect(!cms::auth::verify_password(*hashed, ""), "Argon2id rejects empty verify");
  }
  expect(!cms::auth::hash_password("short12345").has_value(), "rejects <12 char password");
  expect(!cms::auth::hash_password("            ").has_value(), "rejects all-whitespace password");
  expect(!cms::auth::hash_password("").has_value(), "rejects empty password");
  expect(!cms::auth::hash_password("\xe0\xb8\x81\xe0\xb8\x82\xe0\xb8\x83\xe0\xb8\x84").has_value(),
         "rejects 4 Thai codepoints despite 12 UTF-8 bytes");
}

void test_totp_rfc6238() {
  constexpr std::string_view key_str = "12345678901234567890";
  const std::span<const std::uint8_t> key(reinterpret_cast<const std::uint8_t*>(key_str.data()),
                                          key_str.size());
  struct Vector {
    std::int64_t epoch;
    std::string_view expected;
  };
  constexpr std::array<Vector, 6> vectors{{
      {59, "94287082"},
      {1111111109, "07081804"},
      {1111111111, "14050471"},
      {1234567890, "89005924"},
      {2000000000, "69279037"},
      {20000000000, "65353130"},
  }};
  for (const auto& vec : vectors) {
    const auto code = cms::auth::compute_totp_code(key, vec.epoch, 30, 8,
                                                   cms::auth::TotpAlgorithm::sha1);
    expect(code.has_value() && *code == vec.expected,
           "RFC 6238 SHA-1 vector matches for epoch " + std::to_string(vec.epoch));
  }

  const auto c6 = cms::auth::compute_totp_code(key, 1700000010);
  expect(c6.has_value() && c6->size() == 6, "default TOTP is 6 digits");
  if (c6) {
    const auto step_exact = cms::auth::verify_totp_code(key, *c6, 1700000010);
    expect(step_exact.has_value(), "TOTP verifies at exact step");
    const auto step_drift = cms::auth::verify_totp_code(key, *c6, 1700000040);
    expect(step_drift.has_value() && *step_drift == *step_exact,
           "TOTP accepts +1 step drift");
    const auto replay = cms::auth::verify_totp_code(key, *c6, 1700000010, *step_exact);
    expect(!replay.has_value(), "TOTP rejects replayed step");
    const auto older = cms::auth::verify_totp_code(key, *c6, 1700000010, *step_exact + 1);
    expect(!older.has_value(), "TOTP rejects older step");
  }

  cms::auth::TotpReplayGuard guard(2);
  expect(guard.accept_step("p1", 100), "replay guard accepts first step");
  expect(!guard.accept_step("p1", 100), "replay guard rejects duplicate step");
  expect(!guard.accept_step("p1", 99), "replay guard rejects older step");
  expect(guard.accept_step("p1", 101), "replay guard accepts newer step");
  expect(guard.accept_step("p2", 50), "replay guard accepts second principal");
  expect(guard.accept_step("p3", 60), "replay guard evicts oldest under cap");
}

void test_webauthn() {
  const auto challenge = cms::auth::generate_webauthn_challenge();
  expect(challenge.has_value(), "generated WebAuthn challenge");
  constexpr std::string_view origin = "https://learn.example.edu";
  constexpr std::string_view rp_id = "learn.example.edu";

  const auto [p256_key, p256_cose] = generate_p256_key();
  const auto auth_data = make_authenticator_data(rp_id, 0x05U, 10U);
  const auto client_data = make_client_data("webauthn.get", *challenge, origin);
  const auto cd_hash = sha256_bytes(client_data);
  std::vector<std::uint8_t> signed_data = auth_data;
  signed_data.insert(signed_data.end(), cd_hash.begin(), cd_hash.end());
  const auto es256_sig = sign_p256(p256_key.get(), signed_data);

  const cms::auth::WebAuthnAssertionInput es_ok{
      *challenge, origin, rp_id, client_data, auth_data, es256_sig, p256_cose, 9, true,
  };
  expect(cms::auth::verify_webauthn_assertion(es_ok).has_value(), "ES256 P-256 assertion passes");

  auto clone_same = es_ok;
  clone_same.stored_sign_count = 10;
  expect(!cms::auth::verify_webauthn_assertion(clone_same).has_value(),
         "sign_count equality rejected as possible clone");

  auto clone_less = es_ok;
  clone_less.stored_sign_count = 15;
  expect(!cms::auth::verify_webauthn_assertion(clone_less).has_value(),
         "sign_count regression rejected as possible clone");

  auto wrong_origin = es_ok;
  wrong_origin.expected_origin = "https://evil.example.edu";
  expect(!cms::auth::verify_webauthn_assertion(wrong_origin).has_value(),
         "wrong WebAuthn origin rejected");

  auto wrong_rp = es_ok;
  wrong_rp.expected_rp_id = "evil.example.edu";
  expect(!cms::auth::verify_webauthn_assertion(wrong_rp).has_value(),
         "wrong WebAuthn rpIdHash rejected");

  const auto no_uv_data = make_authenticator_data(rp_id, 0x01U, 11U);
  std::vector<std::uint8_t> no_uv_signed = no_uv_data;
  no_uv_signed.insert(no_uv_signed.end(), cd_hash.begin(), cd_hash.end());
  const auto no_uv_sig = sign_p256(p256_key.get(), no_uv_signed);
  const cms::auth::WebAuthnAssertionInput uv_req{
      *challenge, origin, rp_id, client_data, no_uv_data, no_uv_sig, p256_cose, 10, true,
  };
  expect(!cms::auth::verify_webauthn_assertion(uv_req).has_value(), "missing UV rejected when required");
  auto uv_opt = uv_req;
  uv_opt.require_user_verification = false;
  expect(cms::auth::verify_webauthn_assertion(uv_opt).has_value(),
         "missing UV accepted when optional");

  const std::string bad_cross_cd = "{\"type\":\"webauthn.get\",\"challenge\":\"" +
                                   b64url(*challenge) + "\",\"origin\":\"" + std::string(origin) +
                                   "\",\"crossOrigin\":\"false\"}";
  auto bad_cross = es_ok;
  bad_cross.client_data_json = bad_cross_cd;
  expect(!cms::auth::verify_webauthn_assertion(bad_cross).has_value(),
         "non-boolean crossOrigin rejected");

  const std::string nul_cd = "{\"type\":\"webauthn.get\",\"challenge\":\"" + b64url(*challenge) +
                             "\",\"origin\":\"" + std::string(origin) + "\\u0000\"}";
  auto nul_in = es_ok;
  nul_in.client_data_json = nul_cd;
  expect(!cms::auth::verify_webauthn_assertion(nul_in).has_value(),
         "null byte escape in clientDataJSON rejected");

  std::vector<std::uint8_t> dup_cose{0xA2U, 0x01U, 0x01U, 0x01U, 0x02U};
  auto dup_in = es_ok;
  dup_in.public_key_cose = dup_cose;
  expect(!cms::auth::verify_webauthn_assertion(dup_in).has_value(),
         "duplicate CBOR map key in COSE key rejected");

  auto ed_kp = cms::crypto::Ed25519Keypair::generate();
  expect(ed_kp.has_value(), "generated Ed25519 keypair");
  auto ed_cose = cms::auth::encode_cose_ed25519_public_key(ed_kp->public_key());
  expect(ed_cose.has_value(), "encoded Ed25519 COSE key");
  const auto ed_auth_data = make_authenticator_data(rp_id, 0x05U, 0U);
  std::vector<std::uint8_t> ed_signed = ed_auth_data;
  ed_signed.insert(ed_signed.end(), cd_hash.begin(), cd_hash.end());
  std::array<std::uint8_t, crypto_sign_ed25519_BYTES> ed_sig{};
  crypto_sign_ed25519_detached(ed_sig.data(), nullptr, ed_signed.data(), ed_signed.size(),
                               ed_kp->secret_key().data());
  const cms::auth::WebAuthnAssertionInput ed_ok{
      *challenge, origin, rp_id, client_data, ed_auth_data, ed_sig, *ed_cose, 0, true,
  };
  expect(cms::auth::verify_webauthn_assertion(ed_ok).has_value(),
         "Ed25519 assertion passes with zero sign_count");
}

void test_pkce_and_pat_format() {
  constexpr std::string_view verifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
  constexpr std::string_view expected_challenge = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
  const auto challenge = cms::auth::compute_pkce_s256_challenge(verifier);
  expect(challenge.has_value() && *challenge == expected_challenge, "RFC 7636 PKCE S256 vector");
  expect(cms::auth::verify_pkce_s256(verifier, expected_challenge, "S256").has_value(),
         "PKCE S256 verifies");
  expect(!cms::auth::verify_pkce_s256(verifier, verifier, "plain").has_value(),
         "PKCE plain rejected");
  expect(!cms::auth::verify_pkce_s256("short", expected_challenge, "S256").has_value(),
         "PKCE short verifier rejected");
  expect(!cms::auth::verify_pkce_s256(std::string(129, 'a'), expected_challenge, "S256").has_value(),
         "PKCE overlong verifier rejected");

  const std::string body = "cmsl_pat_AbCd1234_0123456789abcdef0123456789abcdef";
  const std::string pat = body + cms::auth::compute_crc32_hex(body);
  const auto prefix = cms::auth::verify_pat_format_and_checksum(pat);
  expect(prefix.has_value() && *prefix == "cmsl_pat_AbCd1234", "valid PAT checksum accepted");
  std::string tampered = pat;
  tampered[20] = (tampered[20] == 'a') ? 'b' : 'a';
  expect(!cms::auth::verify_pat_format_and_checksum(tampered).has_value(),
         "tampered PAT checksum rejected");
  expect(!cms::auth::verify_pat_format_and_checksum("bad_prefix_12345678").has_value(),
         "invalid PAT prefix rejected");
}

void test_csrf_and_cookies() {
  const auto cookie = cms::auth::format_session_cookie("abcDEF123_-xyz", 3600);
  expect(cookie.has_value() &&
             *cookie ==
                 "__Host-cms_session=abcDEF123_-xyz; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=3600",
         "hardened __Host- cookie formatted accurately");
  expect(!cms::auth::format_session_cookie("bad;cookie", 3600).has_value(),
         "cookie rejects semicolon injection");
  expect(!cms::auth::format_session_cookie("tok", -1).has_value(), "cookie rejects negative Max-Age");

  const std::string token = "csrf-sync-token-123";
  const auto hash = sha256_bytes(token);
  const cms::auth::CsrfCheckInput ok_fetch{
      true, "same-origin", "", "https://learn.example.edu", token, hash,
  };
  expect(cms::auth::verify_csrf(ok_fetch).has_value(), "CSRF passes with same-origin + token");

  auto cross_site = ok_fetch;
  cross_site.sec_fetch_site = "cross-site";
  expect(!cms::auth::verify_csrf(cross_site).has_value(), "CSRF rejects cross-site");

  auto same_site = ok_fetch;
  same_site.sec_fetch_site = "same-site";
  expect(!cms::auth::verify_csrf(same_site).has_value(), "CSRF rejects same-site");

  auto origin_ok = ok_fetch;
  origin_ok.sec_fetch_site = "";
  origin_ok.origin = "https://learn.example.edu";
  expect(cms::auth::verify_csrf(origin_ok).has_value(), "CSRF Origin fallback passes");

  auto origin_bad = origin_ok;
  origin_bad.origin = "https://attacker.invalid";
  expect(!cms::auth::verify_csrf(origin_bad).has_value(), "CSRF Origin fallback rejects mismatch");

  auto bad_token = ok_fetch;
  bad_token.provided_csrf_token = "wrong-token";
  expect(!cms::auth::verify_csrf(bad_token).has_value(), "CSRF rejects wrong synchronizer token");

  auto mixed_origin_bad = ok_fetch;
  mixed_origin_bad.origin = "https://attacker.invalid";
  expect(!cms::auth::verify_csrf(mixed_origin_bad).has_value(),
         "CSRF rejects mismatched Origin even when Sec-Fetch-Site is same-origin");

  auto safe_get = cross_site;
  safe_get.is_state_changing = false;
  expect(cms::auth::verify_csrf(safe_get).has_value(), "safe GET bypasses CSRF");
}

void test_rate_limiter() {
  cms::auth::AuthRateLimiter limiter(cms::auth::RateLimitConfig{
      .max_entries = 4,
      .max_attempts = 3,
      .window_seconds = 60,
      .base_lockout_seconds = 10,
      .max_lockout_seconds = 40,
  });
  expect(limiter.record_failure("ip:1", 100).allowed, "failure 1 allowed");
  expect(limiter.record_failure("ip:1", 101).allowed, "failure 2 allowed");
  const auto d3 = limiter.record_failure("ip:1", 102);
  expect(!d3.allowed && d3.retry_after_seconds == 10, "failure 3 locks out for 10s");
  expect(!limiter.check("ip:1", 105).allowed, "locked out during window");
  const auto d4 = limiter.record_failure("ip:1", 106);
  expect(!d4.allowed && d4.retry_after_seconds == 20, "exponential backoff doubles to 20s");
  const auto d5 = limiter.record_failure("ip:1", 107);
  expect(!d5.allowed && d5.retry_after_seconds == 40, "exponential backoff caps at 40s");
  const auto d6 = limiter.record_failure("ip:1", 108);
  expect(!d6.allowed && d6.retry_after_seconds == 40, "backoff remains capped");
  limiter.record_success("ip:1");
  expect(limiter.check("ip:1", 109).allowed, "success clears lockout");

  for (int i = 0; i < 20; ++i) {
    (void)limiter.record_failure("flood:" + std::to_string(i), 200 + i);
  }
  expect(limiter.size() <= 4, "bounded eviction enforces max_entries under flood");

  expect(limiter.record_failure("big-key", 250).allowed, "big-key failure 1");
  (void)limiter.record_failure("big-key", 251);
  expect(!limiter.record_failure("big-key", 252).allowed, "big-key locked at 252");
  expect(!limiter.check("big-key", 100).allowed, "backward clock jump cannot clear lockout");

  const std::string huge_key(1024, 'K');
  expect(limiter.record_failure(huge_key).allowed, "steady_clock overload handles >128B key");
  expect(limiter.size() <= 4, "limiter remains bounded after huge key");
}

void test_oidc_and_paseto_guards() {
  const cms::auth::OidcProviderConfig cfg{
      "school-a", "https://idp.school.ac.th", "cms-client", {"school.ac.th"},
  };
  const cms::auth::OidcIdTokenClaims valid_claims{
      "https://idp.school.ac.th", "cms-client", "sub-123", "student@SCHOOL.AC.TH", true,
      "nonce-1", "Student A", 1000, 1600,
  };
  expect(cms::auth::validate_oidc_callback(cfg, "st-1", "st-1", "nonce-1", valid_claims, 1100)
             .has_value(),
         "valid OIDC callback accepted");

  auto unverified = valid_claims;
  unverified.email_verified = false;
  expect(!cms::auth::validate_oidc_callback(cfg, "st-1", "st-1", "nonce-1", unverified, 1100)
              .has_value(),
         "OIDC email_verified=false rejected");

  auto cross_domain = valid_claims;
  cross_domain.email = "student@evil.invalid";
  expect(!cms::auth::validate_oidc_callback(cfg, "st-1", "st-1", "nonce-1", cross_domain, 1100)
              .has_value(),
         "OIDC cross-domain email rejected");

  auto spoof_domain = valid_claims;
  spoof_domain.email = "student@school.ac.th.evil.invalid";
  expect(!cms::auth::validate_oidc_callback(cfg, "st-1", "st-1", "nonce-1", spoof_domain, 1100)
              .has_value(),
         "OIDC spoofed domain suffix rejected");

  expect(!cms::auth::validate_oidc_callback(cfg, "st-1", "st-wrong", "nonce-1", valid_claims, 1100)
              .has_value(),
         "OIDC state mismatch rejected");
  expect(!cms::auth::validate_oidc_callback(cfg, "st-1", "st-1", "nonce-wrong", valid_claims, 1100)
              .has_value(),
         "OIDC nonce mismatch rejected");

  auto kp = cms::crypto::Ed25519Keypair::generate();
  expect(kp.has_value(), "generated Ed25519 keypair for PASETO");
  cms::authz::CapabilityMask mask;
  mask.grant(cms::authz::Capability::content_read);
  const cms::auth::MintServiceAssertionInput bad_caller{
      "judge", "bank", "cms-auth", "p-1", cms::authz::ActorKind::service, mask, 60, 2000,
  };
  expect(!cms::auth::mint_service_assertion(*kp, "kid-1", bad_caller).has_value(),
         "MintServiceAssertion rejects unauthorized caller SAN");

  const cms::auth::MintServiceAssertionInput peer_unix_mint{
      "gateway", "control", "cms-auth", "p-1", cms::authz::ActorKind::peer_unix, mask, 60, 2000,
  };
  expect(!cms::auth::mint_service_assertion(*kp, "kid-1", peer_unix_mint).has_value(),
         "MintServiceAssertion rejects ActorKind::peer_unix");

  const cms::auth::MintServiceAssertionInput bad_target{
      "gateway", "unknown-svc", "cms-auth", "p-1", cms::authz::ActorKind::service, mask, 60, 2000,
  };
  expect(!cms::auth::mint_service_assertion(*kp, "kid-1", bad_target).has_value(),
         "MintServiceAssertion rejects unknown target_service");

  const cms::auth::MintServiceAssertionInput capped{
      "gateway", "bank", "cms-auth", "p-1", cms::authz::ActorKind::learner, mask, 999, 2000,
  };
  const auto minted = cms::auth::mint_service_assertion(*kp, "kid-1", capped);
  expect(minted.has_value() && minted->expires_at_epoch == 2300,
         "MintServiceAssertion caps TTL to 300s");
  if (minted) {
    const cms::crypto::VerifyAssertionOptions opts{
        "bank", "gateway", "cms-auth", 2050, 5, 300, "",
    };
    const auto verified =
        cms::crypto::verify_assertion(kp->public_key(), minted->paseto_assertion, opts);
    expect(verified.has_value() && verified->peer_san == "gateway" && verified->sub == "p-1",
           "Wave 1 verify_assertion accepts minted PASETO token");
  }
}

void test_live_postgres(std::string_view dsn) {
  cms::db::PoolConfig pool_cfg;
  pool_cfg.dsn = std::string(dsn);
  pool_cfg.min_connections = 1;
  pool_cfg.max_connections = 4;
  pool_cfg.acquire_timeout_ms = 5000;
  pool_cfg.statement_timeout_ms = 5000;
  auto pool = cms::db::PgPool::create(pool_cfg);
  expect(pool.has_value(), "connect to live cms_auth PG pool");
  if (!pool) {
    return;
  }

  auto sealer = build_sealer();
  constexpr std::string_view principal_id = "01950000-0000-7000-8000-000000000001";
  constexpr std::string_view oauth_client_id = "cli-test-client";
  constexpr std::string_view redirect_uri = "https://cli.example.edu/callback";

  {
    auto conn = (*pool)->acquire();
    assert(conn.has_value());
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    const std::array<cms::db::PgParam, 1> pid{cms::db::PgParam::text(principal_id)};
    auto p_ins = tx->exec_params(
        "INSERT INTO principals (id, kind, email, display_name, status, password_hash, capabilities)"
        " VALUES ($1::uuid, 'admin', 'alice@school.ac.th', 'Alice Admin', 'active',"
        "         '$argon2id$placeholder', ARRAY['content:read','content:write','user:read']::text[])",
        pid);
    expect(p_ins.has_value(), "insert test principal");
    const auto client_row = tx->exec_params(
        "SELECT 1 FROM oauth_clients WHERE id = $1",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(oauth_client_id)});
    expect(client_row.has_value() && client_row->row_count() == 1,
           "seeded oauth client visible to cms_auth_app");

    const auto secret = cms::auth::generate_totp_secret();
    assert(secret.has_value());
    const auto enrolled = cms::auth::enroll_totp_factor(*tx, sealer, principal_id, *secret, 1);
    expect(enrolled.has_value() &&
               enrolled->aad_text == "totp:01950000-0000-7000-8000-000000000001|1|mk-test-1",
           "TOTP enrolled with canonical AAD");
    const auto code_now = cms::auth::compute_totp_code(*secret, 1700000000);
    assert(code_now.has_value());
    const auto confirmed =
        cms::auth::confirm_totp_enrollment(*tx, sealer, principal_id, *code_now, 1700000000);
    expect(confirmed.has_value(), "TOTP enrollment confirmed");

    cms::auth::TotpReplayGuard guard;
    const auto v1 =
        cms::auth::verify_totp_factor(*tx, sealer, principal_id, *code_now, 1700000000, std::nullopt, &guard);
    expect(v1.has_value(), "TOTP factor verified first time");
    const auto v_replay =
        cms::auth::verify_totp_factor(*tx, sealer, principal_id, *code_now, 1700000000, std::nullopt, &guard);
    expect(!v_replay.has_value(), "TOTP factor replay rejected");

    const auto rec_codes = cms::auth::generate_recovery_codes(4);
    assert(rec_codes.has_value());
    const auto stored_rc = cms::auth::store_recovery_codes(*tx, principal_id, *rec_codes);
    expect(stored_rc.has_value() && *stored_rc == 4, "stored 4 recovery codes");
    const auto rc_ok = cms::auth::consume_recovery_code(*tx, principal_id, (*rec_codes)[0]);
    expect(rc_ok.has_value(), "recovery code consumed once");
    const auto rc_dup = cms::auth::consume_recovery_code(*tx, principal_id, (*rec_codes)[0]);
    expect(!rc_dup.has_value(), "reused recovery code rejected");

    const auto ed_kp = cms::crypto::Ed25519Keypair::generate();
    assert(ed_kp.has_value());
    const auto ed_cose = cms::auth::encode_cose_ed25519_public_key(ed_kp->public_key());
    assert(ed_cose.has_value());
    const std::array<std::uint8_t, 16> cred_id{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto stored_wa =
        cms::auth::store_webauthn_credential(*tx, principal_id, cred_id, *ed_cose, 0, "Laptop Key");
    expect(stored_wa.has_value(), "stored WebAuthn credential");

    const auto wa_ch = cms::auth::generate_webauthn_challenge();
    assert(wa_ch.has_value());
    const auto wa_ad = make_authenticator_data("learn.example.edu", 0x05U, 1U);
    const auto wa_cd = make_client_data("webauthn.get", *wa_ch, "https://learn.example.edu");
    const auto wa_cdh = sha256_bytes(wa_cd);
    std::vector<std::uint8_t> wa_signed = wa_ad;
    wa_signed.insert(wa_signed.end(), wa_cdh.begin(), wa_cdh.end());
    std::array<std::uint8_t, crypto_sign_ed25519_BYTES> wa_sig{};
    crypto_sign_ed25519_detached(wa_sig.data(), nullptr, wa_signed.data(), wa_signed.size(),
                                 ed_kp->secret_key().data());
    const auto wa_ok = cms::auth::verify_and_update_webauthn_assertion(
        *tx, cred_id, *wa_ch, "https://learn.example.edu", "learn.example.edu", wa_cd, wa_ad, wa_sig);
    expect(wa_ok.has_value() && wa_ok->new_sign_count == 1U, "WebAuthn DB verify updated sign_count");
    const auto wa_clone = cms::auth::verify_and_update_webauthn_assertion(
        *tx, cred_id, *wa_ch, "https://learn.example.edu", "learn.example.edu", wa_cd, wa_ad, wa_sig);
    expect(!wa_clone.has_value(), "WebAuthn DB clone sign_count rejected");

    const auto created_key = cms::auth::create_signing_key(*tx, sealer, "kid-live-1", 1);
    expect(created_key.has_value(), "created envelope-encrypted signing key");
    const auto jwks = cms::auth::export_jwks(*tx);
    expect(jwks.has_value() && jwks->active_kid == "kid-live-1" &&
               jwks->jwks_json.find("\"EdDSA\"") != std::string::npos,
           "JWKS exported active Ed25519 key");

    cms::authz::CapabilityMask paseto_caps;
    paseto_caps.grant(cms::authz::Capability::content_read);
    const auto db_mint = cms::auth::mint_service_assertion_from_db(
        *tx, sealer,
        cms::auth::MintServiceAssertionInput{
            "gateway", "bank", "cms-auth", std::string(principal_id),
            cms::authz::ActorKind::admin, paseto_caps, 60, 0,
        });
    expect(db_mint.has_value() && db_mint->kid == "kid-live-1",
           "minted PASETO v4.public from signing_keys");
    assert(tx->commit().has_value());
  }

  std::string t1;
  std::string csrf1;
  std::string t2;
  std::string family_id;
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    auto s1 = cms::auth::create_session(*tx, principal_id, "TestBrowser/1.0", "192.0.2.10");
    expect(s1.has_value(), "created browser session");
    t1 = s1->opaque_session_token;
    csrf1 = s1->csrf_token;
    family_id = s1->session.family_id;

    const auto v1 = cms::auth::verify_session(
        *tx, t1, cms::auth::CsrfCheckInput{true, "same-origin", "", "", csrf1, {}});
    expect(v1.has_value() && v1->valid && !v1->grace_window_hit, "verified active session");

    const auto r1 = cms::auth::rotate_session(*tx, t1, false, "TestBrowser/1.0", "192.0.2.10");
    expect(r1.has_value() && !r1->grace_window_hit && !r1->theft_detected, "rotated session T1->T2");
    t2 = r1->opaque_session_token;
    expect(r1->session.family_id == family_id, "rotated session keeps family_id");

    const auto step_up_bad = cms::auth::elevate_step_up(*tx, r1->session.session_id, 120);
    expect(!step_up_bad.has_value(), "step-up rejects TTL < 600s");
    const auto step_up_ok = cms::auth::elevate_step_up(*tx, r1->session.session_id, 900);
    expect(step_up_ok.has_value(), "step-up elevates active session");

    const auto grace = cms::auth::verify_session(
        *tx, t1, cms::auth::CsrfCheckInput{false, "", "", "", "", {}});
    expect(grace.has_value() && grace->valid && grace->grace_window_hit,
           "rotated token valid inside 10s grace window");

    const std::array<cms::db::PgParam, 1> fid{cms::db::PgParam::text(family_id)};
    auto expire_grace = tx->exec_params(
        "UPDATE browser_sessions"
        " SET rotated_at = now() - interval '20 seconds',"
        "     grace_until = now() - interval '1 second'"
        " WHERE family_id = $1::uuid AND rotated_at IS NOT NULL",
        fid);
    expect(expire_grace.has_value(), "expired grace_until for theft test");
    assert(tx->commit().has_value());
  }

  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    const auto theft = cms::auth::verify_session(
        *tx, t1, cms::auth::CsrfCheckInput{false, "", "", "", "", {}}, {},
        "req-theft-1", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    expect(theft.has_value() && !theft->valid && theft->theft_detected,
           "post-grace replay detected as theft");
    assert(tx->commit().has_value());
  }

  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    const auto after_theft = cms::auth::verify_session(
        *tx, t2, cms::auth::CsrfCheckInput{false, "", "", "", "", {}});
    expect(after_theft.has_value() && !after_theft->valid,
           "child session T2 revoked after family theft detection");

    const auto ev = tx->exec_params(
        "SELECT subject, payload_proto_type, request_id, traceparent FROM outbox_events"
        " WHERE subject = 'cms.domain.auth.session_theft' AND aggregate_id = $1",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(family_id)});
    expect(ev.has_value() && ev->row_count() == 1 &&
               ev->text(0, 1) == "cms.v1.SessionTheftDetectedEvent" &&
               ev->text(0, 2) == "req-theft-1" && !ev->text(0, 3).empty(),
           "SessionTheftDetectedEvent persisted in outbox_events with correlation headers");

    const std::vector<std::string> over_scopes{"content:read", "infra:write"};
    expect(!cms::auth::create_pat(*tx, principal_id, "over-scoped", over_scopes, 86400).has_value(),
           "create_pat rejects scopes outside live principal caps");

    const std::vector<std::string> pat_scopes{"content:read", "content:write"};
    const auto pat = cms::auth::create_pat(*tx, principal_id, "ci-token", pat_scopes, 86400);
    expect(pat.has_value(), "created PAT");
    const auto intro1 = cms::auth::introspect_pat(*tx, pat->plaintext_token);
    expect(intro1.has_value() && intro1->active &&
               intro1->effective_caps.has(cms::authz::Capability::content_read) &&
               intro1->effective_caps.has(cms::authz::Capability::content_write),
           "PAT introspection returns full intersection");

    auto drop_cap = tx->exec_params(
        "UPDATE principals SET capabilities = ARRAY['content:read']::text[] WHERE id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(principal_id)});
    expect(drop_cap.has_value(), "reduced live principal capabilities");
    const auto intro2 = cms::auth::introspect_pat(*tx, pat->plaintext_token);
    expect(intro2.has_value() && intro2->active &&
               intro2->effective_caps.has(cms::authz::Capability::content_read) &&
               !intro2->effective_caps.has(cms::authz::Capability::content_write),
           "PAT introspection intersects with live principal caps");

    const auto rev_pat = cms::auth::revoke_pat(*tx, pat->token_id, principal_id);
    expect(rev_pat.has_value() && *rev_pat, "revoked PAT");
    const auto intro3 = cms::auth::introspect_pat(*tx, pat->plaintext_token);
    expect(intro3.has_value() && !intro3->active, "revoked PAT no longer active");

    constexpr std::string_view verifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
    const auto challenge = cms::auth::compute_pkce_s256_challenge(verifier);
    assert(challenge.has_value());
    expect(!cms::auth::create_authorization_code(*tx, oauth_client_id, principal_id, redirect_uri,
                                                 *challenge, "plain", pat_scopes)
                .has_value(),
           "OAuth rejects plain PKCE");
    const auto auth_code = cms::auth::create_authorization_code(
        *tx, oauth_client_id, principal_id, redirect_uri, *challenge, "S256", pat_scopes);
    expect(auth_code.has_value(), "created single-use PKCE S256 auth code");
    const auto ex1 = cms::auth::exchange_authorization_code(
        *tx, sealer, oauth_client_id, *auth_code, redirect_uri, verifier, "cms-auth", "cms-api");
    expect(ex1.has_value() && ex1->ok && ex1->scope == "content:read",
           "OAuth exchange issued EdDSA JWT with live capability intersection");

    const auto sk = cms::auth::load_signing_key_by_kid(*tx, sealer, "kid-live-1");
    assert(sk.has_value());
    const auto now_res = tx->exec_params("SELECT EXTRACT(EPOCH FROM now())::bigint::text", {});
    const std::int64_t now_epoch = std::stoll(std::string(now_res->text(0, 0)));
    const auto jwt_ok = cms::auth::verify_eddsa_jwt(sk->keypair.public_key(), "kid-live-1",
                                                    ex1->access_token, now_epoch, "cms-auth", "cms-api");
    expect(jwt_ok.has_value() && jwt_ok->scope == "content:read", "EdDSA JWT verified");

    const auto ex_replay = cms::auth::exchange_authorization_code(
        *tx, sealer, oauth_client_id, *auth_code, redirect_uri, verifier, "cms-auth", "cms-api");
    expect(ex_replay.has_value() && !ex_replay->ok, "replayed auth code rejected");

    const auto ref1 = cms::auth::exchange_refresh_token(
        *tx, sealer, oauth_client_id, ex1->refresh_token, "cms-auth", "cms-api");
    expect(ref1.has_value() && ref1->ok && !ref1->theft_detected, "rotated OAuth refresh token");
    const auto ref_reuse = cms::auth::exchange_refresh_token(
        *tx, sealer, oauth_client_id, ex1->refresh_token, "cms-auth", "cms-api");
    expect(ref_reuse.has_value() && !ref_reuse->ok && ref_reuse->theft_detected,
           "reused refresh token triggers family revocation");

    const cms::auth::OidcProviderConfig oidc_cfg{
        "school-th", "https://idp.school.ac.th", "cms-web", {"school.ac.th"},
    };
    const cms::auth::OidcIdTokenClaims link_claims{
        "https://idp.school.ac.th", "cms-web", "oidc-sub-1", "alice@school.ac.th", true,
        "n1", "Alice", now_epoch - 10, now_epoch + 300,
    };
    const auto admin_link = cms::auth::resolve_or_link_oidc_identity(
        *tx, oidc_cfg, "s1", "s1", "n1", link_claims, now_epoch);
    expect(!admin_link.has_value(),
           "OIDC email auto-link refuses admin accounts");

    auto make_learner = tx->exec_params(
        "INSERT INTO principals (id, kind, email, display_name, status, capabilities)"
        " VALUES ('01950000-0000-7000-8000-000000000002'::uuid, 'learner', 'bob@school.ac.th',"
        "         'Bob Learner', 'active', ARRAY['content:read']::text[])",
        {});
    expect(make_learner.has_value(), "inserted learner principal for OIDC link test");
    auto bob_claims = link_claims;
    bob_claims.sub = "oidc-sub-bob";
    bob_claims.email = "bob@school.ac.th";
    const auto linked = cms::auth::resolve_or_link_oidc_identity(
        *tx, oidc_cfg, "s1", "s1", "n1", bob_claims, now_epoch);
    expect(linked.has_value() &&
               linked->principal_id == "01950000-0000-7000-8000-000000000002" &&
               linked->newly_linked && !linked->newly_provisioned,
           "verified matching-domain OIDC linked to existing learner principal");

    const auto rt_scopes = tx->exec_params(
        "SELECT array_to_string(scopes, ' ') FROM oauth_refresh_tokens"
        " WHERE principal_id = $1::uuid"
        " ORDER BY created_at DESC LIMIT 1",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(principal_id)});
    expect(rt_scopes.has_value() && rt_scopes->row_count() == 1 &&
               rt_scopes->text(0, 0) == "content:read",
           "oauth_refresh_tokens persists intersected effective scopes only");

    assert(tx->commit().has_value());
  }

  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    assert(tx.has_value());
    const cms::auth::CloseAccountInput close_in{
        std::string(principal_id),
        std::string(principal_id),
        cms::authz::ActorKind::admin,
        "user_requested_erasure",
        "req-1",
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
    };
    const auto closed = cms::auth::close_account(*tx, close_in);
    expect(closed.has_value(), "close_account succeeded");

    const std::array<cms::db::PgParam, 1> pid{cms::db::PgParam::text(principal_id)};
    const auto prow = tx->exec_params(
        "SELECT email, display_name, password_hash IS NULL, status, closed_at IS NOT NULL"
        " FROM principals WHERE id = $1::uuid",
        pid);
    expect(prow.has_value() && prow->row_count() == 1 &&
               prow->text(0, 0) == "closed-01950000-0000-7000-8000-000000000001@erased.invalid" &&
               prow->text(0, 1) == "Closed Account" && prow->text(0, 2) == "t" &&
               prow->text(0, 3) == "closed" && prow->text(0, 4) == "t",
           "principal tombstoned properly");

    for (const std::string_view tbl :
         {"oidc_identities", "webauthn_credentials", "totp_factors", "recovery_codes"}) {
      const std::string q = "SELECT count(*)::text FROM " + std::string(tbl) +
                            " WHERE principal_id = $1::uuid";
      const auto cnt = tx->exec_params(q, pid);
      expect(cnt.has_value() && cnt->text(0, 0) == "0",
             "erased rows from " + std::string(tbl));
    }

    const auto srow = tx->exec_params(
        "SELECT count(*)::text FROM browser_sessions"
        " WHERE principal_id = $1::uuid AND (user_agent <> '' OR client_ip IS NOT NULL OR revoked_at IS NULL)",
        pid);
    expect(srow.has_value() && srow->text(0, 0) == "0", "wiped PII and revoked browser sessions");

    const auto ac_ev = tx->exec_params(
        "SELECT subject, payload_proto_type FROM outbox_events"
        " WHERE subject = 'cms.domain.auth.account_closed' AND aggregate_id = $1",
        pid);
    expect(ac_ev.has_value() && ac_ev->row_count() == 1 &&
               ac_ev->text(0, 1) == "cms.v1.AccountClosedEvent",
           "AccountClosedEvent persisted in outbox_events");
    assert(tx->commit().has_value());
  }
}

}  // namespace

int main() {
  test_argon2id();
  test_totp_rfc6238();
  test_webauthn();
  test_pkce_and_pat_format();
  test_csrf_and_cookies();
  test_rate_limiter();
  test_oidc_and_paseto_guards();

  const char* dsn = std::getenv("CMS_WAVE2_AUTH_DSN");
  if (dsn != nullptr && std::string_view{dsn}.size() > 0) {
    test_live_postgres(dsn);
  } else {
    std::cout << "CMS_WAVE2_AUTH_DSN not set; skipped live PG tests\n";
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "All cms_auth tests passed\n";
  return 0;
}
