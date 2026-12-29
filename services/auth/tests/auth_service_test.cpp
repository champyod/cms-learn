#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <grpcpp/grpcpp.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/params.h>
#include <openssl/rsa.h>
#include <sodium.h>
#include <unistd.h>

#include <cms/auth/accounts.hpp>
#include <cms/auth/auth_config.hpp>
#include <cms/auth/auth_grpc_service.hpp>
#include <cms/auth/base64url.hpp>
#include <cms/auth/cbor.hpp>
#include <cms/auth/challenge_store.hpp>
#include <cms/auth/json_lite.hpp>
#include <cms/auth/oidc_client.hpp>
#include <cms/auth/principal_flows.hpp>
#include <cms/auth/san.hpp>
#include <cms/auth/seal_config.hpp>
#include <cms/auth/uuid.hpp>
#include <cms/auth/webauthn_json.hpp>
#include "outbox_relay.hpp"
#include "otlp_runtime.hpp"
#include <cms/crypto/paseto.hpp>
#include <cms/db/outbox_store.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/server.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
  }
}

auto sha256_bytes(std::string_view input) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> out{};
  crypto_hash_sha256(out.data(), reinterpret_cast<const unsigned char*>(input.data()),
                     input.size());
  return out;
}

void append_cbor_header(std::vector<std::uint8_t>& out, std::uint8_t major, std::uint64_t value) {
  const std::uint32_t major_bits = static_cast<std::uint32_t>(major) << 5U;
  if (value < 24) {
    out.push_back(static_cast<std::uint8_t>(major_bits | value));
  } else if (value < 256) {
    out.push_back(static_cast<std::uint8_t>(major_bits | 24U));
    out.push_back(static_cast<std::uint8_t>(value));
  } else {
    out.push_back(static_cast<std::uint8_t>(major_bits | 25U));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  }
}

void append_cbor_text(std::vector<std::uint8_t>& out, std::string_view text) {
  append_cbor_header(out, 3, text.size());
  out.insert(out.end(), text.begin(), text.end());
}

void append_cbor_bytes(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> data) {
  append_cbor_header(out, 2, data.size());
  out.insert(out.end(), data.begin(), data.end());
}

auto make_attestation_object(std::span<const std::uint8_t> auth_data) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out;
  append_cbor_header(out, 5, 3);
  append_cbor_text(out, "fmt");
  append_cbor_text(out, "none");
  append_cbor_text(out, "attStmt");
  append_cbor_header(out, 5, 0);
  append_cbor_text(out, "authData");
  append_cbor_bytes(out, auth_data);
  return out;
}

auto make_attestation_object_with_format(std::span<const std::uint8_t> auth_data,
                                         std::optional<std::string_view> fmt)
    -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out;
  append_cbor_header(out, 5, fmt.has_value() ? 3 : 2);
  if (fmt) {
    append_cbor_text(out, "fmt");
    append_cbor_text(out, *fmt);
  }
  append_cbor_text(out, "attStmt");
  append_cbor_header(out, 5, 0);
  append_cbor_text(out, "authData");
  append_cbor_bytes(out, auth_data);
  return out;
}

auto make_attestation_object_duplicate_fmt(std::span<const std::uint8_t> auth_data)
    -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out;
  append_cbor_header(out, 5, 4);
  append_cbor_text(out, "fmt");
  append_cbor_text(out, "none");
  append_cbor_text(out, "fmt");
  append_cbor_text(out, "packed");
  append_cbor_text(out, "attStmt");
  append_cbor_header(out, 5, 0);
  append_cbor_text(out, "authData");
  append_cbor_bytes(out, auth_data);
  return out;
}

auto make_registration_auth_data(std::string_view rp_id, std::span<const std::uint8_t> cred_id,
                                 std::span<const std::uint8_t> cose_key) -> std::vector<std::uint8_t> {
  const auto rp_hash = sha256_bytes(rp_id);
  std::vector<std::uint8_t> out(rp_hash.begin(), rp_hash.end());
  out.push_back(0x45U);
  out.insert(out.end(), {0, 0, 0, 0});
  out.insert(out.end(), 16, 0);
  out.push_back(static_cast<std::uint8_t>((cred_id.size() >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(cred_id.size() & 0xFFU));
  out.insert(out.end(), cred_id.begin(), cred_id.end());
  out.insert(out.end(), cose_key.begin(), cose_key.end());
  return out;
}

auto make_assertion_auth_data(std::string_view rp_id, std::uint32_t sign_count)
    -> std::vector<std::uint8_t> {
  const auto rp_hash = sha256_bytes(rp_id);
  std::vector<std::uint8_t> out(rp_hash.begin(), rp_hash.end());
  out.push_back(0x05U);
  out.push_back(static_cast<std::uint8_t>((sign_count >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((sign_count >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((sign_count >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(sign_count & 0xFFU));
  return out;
}

void test_utilities() {
  std::vector<std::uint8_t> raw{0, 1, 2, 253, 254, 255};
  const std::string encoded = cms::auth::encode_b64url(raw);
  auto decoded = cms::auth::decode_b64url(encoded);
  expect(decoded.has_value() && *decoded == raw, "base64url roundtrip");
  expect(!cms::auth::decode_b64url("a+b/").has_value(), "base64url rejects non-urlsafe chars");
  expect(!cms::auth::decode_b64url("A").has_value(), "base64url rejects invalid length");

  expect(cms::auth::service_name_from_san("cms-gateway").value_or("") == "gateway",
         "service_name_from_san strips cms- prefix");
  expect(!cms::auth::service_name_from_san("gateway").has_value(),
         "service_name_from_san rejects bare name");
  expect(cms::auth::san_for_service("bank").value_or("") == "cms-bank",
         "san_for_service builds raw SAN");
  expect(cms::auth::normalize_assertion_audience("bank").value_or("") == "bank",
         "normalize_assertion_audience accepts bare service");
  expect(!cms::auth::normalize_assertion_audience("cms-bank").has_value(),
         "normalize_assertion_audience rejects prefixed SAN");
  expect(!cms::auth::normalize_assertion_audience("unknown").has_value(),
         "normalize_assertion_audience rejects unknown service");
  expect(cms::auth::is_allowed_assertion_caller("cms-submission"),
         "cms-submission is an allowed assertion caller");
  expect(!cms::auth::is_allowed_assertion_caller("cms-judge"),
         "cms-judge is not an allowed assertion caller");
}

void test_json_and_webauthn_parse() {
  auto parsed = cms::auth::parse_json(R"({"a":"x","b":[1,true,null],"c":{"d":"\u00e9"}})");
  expect(parsed.has_value() && parsed->string_at("a").value_or("") == "x", "json object parse");
  expect(parsed.has_value() && parsed->find("b")->array_value.size() == 3, "json array parse");
  expect(!cms::auth::parse_json(R"({"a":1,"a":2})").has_value(), "json rejects duplicate keys");
  expect(!cms::auth::parse_json(R"({"a":1} trailing)").has_value(), "json rejects trailing data");
  expect(cms::auth::json_escape("a\"b\n") == "a\\\"b\\n", "json_escape escapes quotes/newline");

  auto keypair = cms::crypto::Ed25519Keypair::generate();
  assert(keypair.has_value());
  auto cose = cms::auth::encode_cose_ed25519_public_key(keypair->public_key());
  assert(cose.has_value());
  const std::string rp_id = "learn.example.edu";
  const std::string origin = "https://learn.example.edu";
  const std::vector<std::uint8_t> cred_id{9, 8, 7, 6, 5, 4, 3, 2, 1};
  std::vector<std::uint8_t> challenge(32, 0x5AU);
  const auto auth_data = make_registration_auth_data(rp_id, cred_id, *cose);
  const auto att_obj = make_attestation_object(auth_data);
  const auto client_data = "{\"type\":\"webauthn.create\",\"challenge\":\"" +
                           cms::auth::encode_b64url(challenge) + "\",\"origin\":\"" + origin + "\"}";
  const std::string att_json = "{\"id\":\"" + cms::auth::encode_b64url(cred_id) +
                               "\",\"response\":{\"clientDataJSON\":\"" +
                               cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                   reinterpret_cast<const std::uint8_t*>(client_data.data()),
                                   client_data.size())) +
                               "\",\"attestationObject\":\"" +
                               cms::auth::encode_b64url(att_obj) + "\"}}";
  auto reg = cms::auth::parse_attestation_json(att_json);
  expect(reg.has_value() && reg->credential_id == cred_id &&
             reg->public_key_cose == *cose && reg->sign_count == 0,
         "attestation JSON + CBOR parse extracts credential and COSE key");
  expect(reg.has_value() && reg->client_data_json == client_data,
         "attestation JSON preserves clientDataJSON");
  expect(!cms::auth::parse_attestation_json("{\"id\":\"@@\"}").has_value(),
         "attestation JSON rejects malformed base64url");

  const auto as_auth = make_assertion_auth_data(rp_id, 7);
  const std::string as_client = "{\"type\":\"webauthn.get\",\"challenge\":\"" +
                                cms::auth::encode_b64url(challenge) + "\",\"origin\":\"" + origin +
                                "\"}";
  const std::string as_json = "{\"id\":\"" + cms::auth::encode_b64url(cred_id) +
                              "\",\"response\":{\"clientDataJSON\":\"" +
                              cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                  reinterpret_cast<const std::uint8_t*>(as_client.data()),
                                  as_client.size())) +
                              "\",\"authenticatorData\":\"" +
                              cms::auth::encode_b64url(as_auth) + "\",\"signature\":\"" +
                              cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                  reinterpret_cast<const std::uint8_t*>(as_auth.data()),
                                  as_auth.size())) +
                              "\"}}";
  auto assertion = cms::auth::parse_assertion_json(as_json);
  expect(assertion.has_value() && assertion->authenticator_data == as_auth &&
             assertion->credential_id == cred_id && !assertion->signature.empty(),
         "assertion JSON parse extracts fields");
}

void test_attestation_format_policy() {
  auto keypair = cms::crypto::Ed25519Keypair::generate();
  assert(keypair.has_value());
  auto cose = cms::auth::encode_cose_ed25519_public_key(keypair->public_key());
  assert(cose.has_value());
  const std::vector<std::uint8_t> cred_id{9, 8, 7, 6, 5, 4, 3, 2, 1};
  const auto auth_data = make_registration_auth_data("learn.example.edu", cred_id, *cose);

  auto accepted = cms::auth::parse_attestation_object(
      make_attestation_object_with_format(auth_data, "none"));
  expect(accepted.has_value() && accepted->credential_id == cred_id &&
             accepted->public_key_cose == *cose,
         "attestationObject fmt none accepted");

  for (const std::string_view fmt : {"packed", "tpm", "unknown"}) {
    auto rejected = cms::auth::parse_attestation_object(
        make_attestation_object_with_format(auth_data, fmt));
    expect(!rejected.has_value() &&
               rejected.error().code == cms::ErrorCode::invalid_argument &&
               rejected.error().message.find(fmt) != std::string::npos &&
               rejected.error().message.find("none") != std::string::npos,
           "attestationObject rejects fmt " + std::string(fmt) + " and names the format");
  }

  auto missing = cms::auth::parse_attestation_object(
      make_attestation_object_with_format(auth_data, std::nullopt));
  expect(!missing.has_value() && missing.error().code == cms::ErrorCode::invalid_argument &&
             missing.error().message.find("missing fmt") != std::string::npos,
         "attestationObject rejects missing fmt");

  auto duplicate = cms::auth::parse_attestation_object(
      make_attestation_object_duplicate_fmt(auth_data));
  expect(!duplicate.has_value() && duplicate.error().code == cms::ErrorCode::invalid_argument &&
             duplicate.error().message.find("duplicate fmt") != std::string::npos,
         "attestationObject rejects duplicate fmt");

  const std::string client_data =
      "{\"type\":\"webauthn.create\",\"challenge\":\"AAAA\",\"origin\":\"https://learn.example.edu\"}";
  const std::string packed_json = "{\"id\":\"" + cms::auth::encode_b64url(cred_id) +
                                  "\",\"response\":{\"clientDataJSON\":\"" +
                                  cms::auth::encode_b64url(std::span<const std::uint8_t>(
                                      reinterpret_cast<const std::uint8_t*>(client_data.data()),
                                      client_data.size())) +
                                  "\",\"attestationObject\":\"" +
                                  cms::auth::encode_b64url(make_attestation_object_with_format(
                                      auth_data, "packed")) +
                                  "\"}}";
  auto registration = cms::auth::parse_attestation_json(packed_json);
  expect(!registration.has_value() && registration.error().code == cms::ErrorCode::invalid_argument &&
             registration.error().message.find("packed") != std::string::npos,
         "registration JSON rejects packed attestationObject naming the format");
}

void test_seal_decode() {
  std::array<std::uint8_t, 32> key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(i + 1);
  }
  auto raw = cms::auth::decode_master_key_material(key, "TEST_KEY");
  expect(raw.has_value() && *raw == key, "seal decode accepts 32 raw bytes");
  const std::string hex =
      "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20\n";
  auto from_hex = cms::auth::decode_master_key_material(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(hex.data()), hex.size()),
      "TEST_KEY");
  expect(from_hex.has_value() && *from_hex == key, "seal decode accepts 64 hex chars with newline");
  const std::string b64 = cms::auth::encode_b64url(key);
  auto from_b64 = cms::auth::decode_master_key_material(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(b64.data()), b64.size()),
      "TEST_KEY");
  expect(from_b64.has_value() && *from_b64 == key, "seal decode accepts base64url of 32 bytes");
  const std::string bad = "not-a-key";
  auto rejected = cms::auth::decode_master_key_material(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bad.data()), bad.size()),
      "TEST_KEY");
  expect(!rejected.has_value(), "seal decode rejects malformed key");

  const std::filesystem::path key_path =
      std::filesystem::temp_directory_path() /
      ("cms-auth-seal-test-" + std::to_string(static_cast<long long>(::getpid())) + ".key");
  {
    std::ofstream out{key_path, std::ios::binary};
    out.write(reinterpret_cast<const char*>(key.data()), static_cast<std::streamsize>(key.size()));
  }
  cms::rpc::RuntimeConfig runtime;
  runtime.seal_master_key_id = "mk-test-1";
  runtime.seal_master_key_file = "/nonexistent/old_seal_master_key";
  auto env_lookup = [key_path](std::string_view name) -> std::optional<std::string> {
    if (name == "CMS_AUTH_SEAL_MASTER_KEY") {
      return key_path.string();
    }
    return std::nullopt;
  };
  auto sealer = cms::auth::build_sealer_from_runtime(runtime, env_lookup);
  expect(sealer.has_value(), "auth seal key loads from CMS_AUTH_SEAL_MASTER_KEY file path");
  auto missing_env = cms::auth::build_sealer_from_runtime(
      runtime, [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
  expect(!missing_env.has_value() &&
             missing_env.error().message.find("CMS_AUTH_SEAL_MASTER_KEY") != std::string::npos,
         "missing CMS_AUTH_SEAL_MASTER_KEY fails loudly naming the env var");
  runtime.seal_master_key_previous_id = "mk-test-0";
  auto prev_lookup = [key_path](std::string_view name) -> std::optional<std::string> {
    if (name == "CMS_AUTH_SEAL_MASTER_KEY" || name == "CMS_AUTH_SEAL_MASTER_KEY_PREVIOUS") {
      return key_path.string();
    }
    return std::nullopt;
  };
  auto dual = cms::auth::build_sealer_from_runtime(runtime, prev_lookup);
  expect(dual.has_value(), "auth seal ring loads previous key from CMS_AUTH_SEAL_MASTER_KEY_PREVIOUS");
  std::error_code ec;
  std::filesystem::remove(key_path, ec);
}

void test_outbox_config() {
  auto lookup = [](std::string_view name) -> std::optional<std::string> {
    if (name == "CMS_NATS_URL") {
      return "tls://nats:4222";
    }
    if (name == "CMS_MTLS_CA_FILE") {
      return "/tls/ca.crt";
    }
    if (name == "CMS_MTLS_CERT_FILE") {
      return "/tls/tls.crt";
    }
    if (name == "CMS_MTLS_KEY_FILE") {
      return "/tls/tls.key";
    }
    return std::nullopt;
  };
  auto loaded = cms::auth::load_outbox_relay_config(lookup);
  expect(loaded.has_value() && loaded->nats.host == "nats" && loaded->nats.port == 4222 &&
             loaded->nats.tls_enabled && loaded->nats.tls_ca_file == "/tls/ca.crt" &&
             loaded->nats.tls_server_name == "nats" &&
             loaded->nats.client_name == "cms-auth-outbox",
         "auth outbox relay loads NATS TLS config with CMS_MTLS_* fallback");
  auto missing = cms::auth::load_outbox_relay_config(
      [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
  expect(!missing.has_value() &&
             missing.error().message.find("CMS_NATS_URL") != std::string::npos,
         "auth outbox relay names missing CMS_NATS_URL");

  const std::filesystem::path pass_path =
      std::filesystem::temp_directory_path() /
      ("cms-auth-valkey-pass-" + std::to_string(static_cast<long long>(::getpid())));
  {
    std::ofstream out{pass_path, std::ios::binary};
    out << "valkey-secret\n";
  }
  auto valkey_lookup = [pass_path](std::string_view name) -> std::optional<std::string> {
    if (name == "CMS_VALKEY_URL") {
      return "rediss://valkey:6379";
    }
    if (name == "CMS_VALKEY_PASSWORD_FILE") {
      return pass_path.string();
    }
    if (name == "CMS_VALKEY_CA_FILE") {
      return "/valkey/ca.crt";
    }
    if (name == "CMS_VALKEY_CERT_FILE") {
      return "/valkey/tls.crt";
    }
    if (name == "CMS_VALKEY_KEY_FILE") {
      return "/valkey/tls.key";
    }
    if (name == "CMS_VALKEY_SERVER_NAME") {
      return "valkey";
    }
    return std::nullopt;
  };
  auto rate = cms::auth::load_auth_rate_limit_config(valkey_lookup);
  expect(rate.has_value() && rate->valkey.host == "valkey" && rate->valkey.port == 6379 &&
             rate->valkey.tls_enabled && rate->valkey.tls_ca_file == "/valkey/ca.crt" &&
             rate->valkey.tls_cert_file == "/valkey/tls.crt" &&
             rate->valkey.tls_key_file == "/valkey/tls.key" &&
             rate->valkey.tls_server_name == "valkey" &&
             rate->valkey.password_env_name == "CMS_AUTH_VALKEY_PASSWORD",
         "auth rate limit config loads CMS_VALKEY_* TLS settings and password file");
  std::error_code pass_ec;
  std::filesystem::remove(pass_path, pass_ec);
}

void test_otlp_runtime() {
  const char* previous = std::getenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  const std::optional<std::string> saved =
      previous == nullptr ? std::nullopt : std::optional<std::string>{previous};
  unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  auto off = cms::auth::build_otlp_exporter("auth");
  expect(off.has_value() && *off == nullptr,
         "auth OTLP env unset builds no exporter without error");
  setenv("OTEL_EXPORTER_OTLP_ENDPOINT", "http://127.0.0.1:4318", 1);
  auto on = cms::auth::build_otlp_exporter("auth");
  expect(on.has_value() && *on != nullptr, "auth OTLP env set builds an exporter");
  if (on.has_value() && *on != nullptr) {
    auto& exporter = **on;
    cms::auth::record_startup_span(exporter, "auth");
    cms::auth::record_operation_span(exporter, "auth.outbox_relay", 1000, 2000000, true);
    const auto spans = exporter.span_queue().drain(10);
    expect(spans.size() == 2 && spans[0].name == "auth.startup" &&
               spans[1].name == "auth.outbox_relay" &&
               spans[0].trace_id.size() == 32 && spans[0].span_id.size() == 16 &&
               spans[0].ok && spans[1].ok,
           "auth OTLP runtime records startup and outbox relay spans");
    const auto stats = exporter.stats();
    expect(stats.exported_spans == 0 && stats.exported_batches == 0 &&
               stats.export_failures == 0 && stats.dropped_spans == 0,
           "auth OTLP exporter stats start at zero");
  }
  setenv("OTEL_EXPORTER_OTLP_ENDPOINT", "not-a-url", 1);
  auto bad = cms::auth::build_otlp_exporter("auth");
  expect(!bad.has_value() && bad.error().code == cms::ErrorCode::invalid_argument,
         "auth OTLP endpoint set but invalid fails loudly");
  if (saved.has_value()) {
    setenv("OTEL_EXPORTER_OTLP_ENDPOINT", saved->c_str(), 1);
  } else {
    unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  }
}

auto run_command(const std::string& command) -> bool { return std::system(command.c_str()) == 0; }

struct RsaTestKey {
  EVP_PKEY* pkey{nullptr};
  std::string n_b64;
  std::string e_b64;

  RsaTestKey() = default;
  RsaTestKey(const RsaTestKey&) = delete;
  auto operator=(const RsaTestKey&) -> RsaTestKey& = delete;
  ~RsaTestKey() {
    if (pkey != nullptr) {
      EVP_PKEY_free(pkey);
    }
  }

  auto generate() -> bool {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    if (ctx == nullptr) {
      return false;
    }
    bool ok = EVP_PKEY_keygen_init(ctx) == 1 &&
              EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) == 1 &&
              EVP_PKEY_generate(ctx, &pkey) == 1 && pkey != nullptr;
    EVP_PKEY_CTX_free(ctx);
    if (!ok) {
      return false;
    }
    BIGNUM* raw_n = nullptr;
    BIGNUM* raw_e = nullptr;
    if (EVP_PKEY_get_bn_param(pkey, "n", &raw_n) != 1 ||
        EVP_PKEY_get_bn_param(pkey, "e", &raw_e) != 1) {
      if (raw_n != nullptr) {
        BN_free(raw_n);
      }
      if (raw_e != nullptr) {
        BN_free(raw_e);
      }
      return false;
    }
    std::vector<std::uint8_t> n(BN_num_bytes(raw_n));
    std::vector<std::uint8_t> e(BN_num_bytes(raw_e));
    BN_bn2bin(raw_n, n.data());
    BN_bn2bin(raw_e, e.data());
    BN_free(raw_n);
    BN_free(raw_e);
    n_b64 = cms::auth::encode_b64url(n);
    e_b64 = cms::auth::encode_b64url(e);
    return true;
  }

  auto sign(std::string_view input) -> std::string {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
      return {};
    }
    std::vector<std::uint8_t> sig;
    std::size_t sig_len = 0;
    const bool ok =
        EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
        EVP_DigestSign(ctx, nullptr, &sig_len,
                       reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 1;
    sig.resize(sig_len);
    const bool ok2 =
        ok && EVP_DigestSign(ctx, sig.data(), &sig_len,
                             reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok2) {
      return {};
    }
    sig.resize(sig_len);
    return cms::auth::encode_b64url(sig);
  }
};

auto make_id_token(RsaTestKey& key, std::string_view payload_json) -> std::string {
  const std::string header = R"({"alg":"RS256","typ":"JWT","kid":"k1"})";
  const std::string signing_input =
      cms::auth::encode_b64url(std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(header.data()), header.size())) +
      "." +
      cms::auth::encode_b64url(std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(payload_json.data()), payload_json.size()));
  return signing_input + "." + key.sign(signing_input);
}

class FakeOidcHttp final : public cms::auth::OidcHttpClient {
 public:
  std::string jwks_body;
  std::string token_body;
  std::string last_post_body;

  auto get(std::string_view /*url*/) -> cms::Result<cms::auth::OidcHttpResponse> override {
    return cms::auth::OidcHttpResponse{200, jwks_body};
  }
  auto post_form(std::string_view /*url*/, std::string_view form_body)
      -> cms::Result<cms::auth::OidcHttpResponse> override {
    last_post_body = std::string(form_body);
    return cms::auth::OidcHttpResponse{200, token_body};
  }
};

auto make_provider(const std::string& origin) -> cms::auth::OidcProviderRuntimeConfig {
  cms::auth::OidcProviderRuntimeConfig provider;
  provider.provider_id = "school";
  provider.label = "School SSO";
  provider.issuer = "https://idp.school.ac.th";
  provider.client_id = "cms-web";
  provider.authorization_endpoint = "https://idp.school.ac.th/authorize";
  provider.token_endpoint = "https://idp.school.ac.th/token";
  provider.jwks_uri = "https://idp.school.ac.th/jwks";
  provider.redirect_uri = origin + "/auth/oidc/callback";
  provider.allowed_domains = {"school.ac.th"};
  provider.scopes = {"openid", "email", "profile"};
  return provider;
}

void test_oidc_id_token_verify() {
  RsaTestKey rsa;
  expect(rsa.generate(), "generated RSA test key");
  FakeOidcHttp http;
  http.jwks_body = R"({"keys":[{"kty":"RSA","kid":"k1","alg":"RS256","use":"sig","n":")" +
                   rsa.n_b64 + R"(","e":")" + rsa.e_b64 + R"("}]})";
  auto provider = make_provider("https://learn.example.edu");
  cms::auth::OidcIdTokenVerifier verifier(&http);
  const std::int64_t now = 1800000000;
  const std::string payload = "{\"iss\":\"https://idp.school.ac.th\",\"aud\":\"cms-web\","
                              "\"sub\":\"sub-1\",\"email\":\"student@school.ac.th\","
                              "\"email_verified\":true,\"nonce\":\"n-1\",\"name\":\"Student\","
                              "\"iat\":" + std::to_string(now - 10) + ",\"exp\":" +
                              std::to_string(now + 300) + "}";
  const auto token = make_id_token(rsa, payload);
  auto claims = verifier.verify(provider, token, now);
  expect(claims.has_value() && claims->sub == "sub-1" &&
             claims->email == "student@school.ac.th" && claims->email_verified &&
             claims->nonce == "n-1" && claims->display_name == "Student",
         "OIDC ID token RS256 verified and claims extracted");
  std::string tampered = token;
  tampered.back() = (tampered.back() == 'A') ? 'B' : 'A';
  expect(!verifier.verify(provider, tampered, now).has_value(),
         "OIDC ID token tampered signature rejected");
  auto wrong = make_provider("https://learn.example.edu");
  wrong.client_id = "other-client";
  expect(!verifier.verify(wrong, token, now).has_value(), "OIDC ID token aud mismatch rejected");

  auto providers = cms::auth::parse_oidc_providers(
      R"({"providers":[{"provider_id":"school","issuer":"https://idp.school.ac.th",)"
      R"("client_id":"cms-web","authorization_endpoint":"https://idp.school.ac.th/authorize",)"
      R"("token_endpoint":"https://idp.school.ac.th/token","jwks_uri":"https://idp.school.ac.th/jwks",)"
      R"("redirect_uri":"https://learn.example.edu/auth/oidc/callback","allowed_domains":["school.ac.th"]}]})");
  expect(providers.has_value() && providers->size() == 1 &&
             (*providers)[0].provider_id == "school",
         "OIDC providers JSON parses");
  expect(!cms::auth::parse_oidc_providers(
              R"({"providers":[{"provider_id":"x","issuer":"http://insecure",)"
              R"("client_id":"c","authorization_endpoint":"http://insecure/a",)"
              R"("token_endpoint":"http://insecure/t","jwks_uri":"http://insecure/j",)"
              R"("redirect_uri":"http://insecure/cb","allowed_domains":["a.b"]}]})")
              .has_value(),
         "OIDC providers reject non-HTTPS endpoints");
  auto url = cms::auth::build_oidc_authorize_url(provider, "st-1", "n-1",
                                                 std::string(43, 'c'));
  expect(url.has_value() && url->find("code_challenge_method=S256") != std::string::npos &&
             url->find("state=st-1") != std::string::npos &&
             url->find("redirect_uri=https%3A%2F%2Flearn.example.edu%2Fauth%2Foidc%2Fcallback") !=
                 std::string::npos,
         "OIDC authorize URL builds encoded parameters");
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

struct CertFixtures {
  std::filesystem::path dir;
  bool ok{false};

  ~CertFixtures() {
    std::error_code ec;
    if (!dir.empty()) {
      std::filesystem::remove_all(dir, ec);
    }
  }

  auto issue(const std::string& name, const std::string& san) -> bool {
    const auto prefix = (dir / name).string();
    if (!run_command("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_command("openssl req -new -key " + prefix + ".key -out " + prefix +
                     ".csr -subj \"/CN=" + san + "\" >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "subjectAltName=DNS:" << san << "\nbasicConstraints=CA:FALSE\n";
    }
    return run_command("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / "ca.crt").string() +
                       " -CAkey " + (dir / "ca.key").string() + " -CAcreateserial -out " + prefix +
                       ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
  }

  auto generate() -> bool {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_auth_test_" + std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return false;
    }
    if (!run_command("openssl genrsa -out " + (dir / "ca.key").string() + " 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_command("openssl req -x509 -new -key " + (dir / "ca.key").string() + " -out " +
                     (dir / "ca.crt").string() + " -days 2 -subj \"/CN=cms-auth-test-ca\" >/dev/null 2>&1")) {
      return false;
    }
    ok = issue("srv", "cms-auth") && issue("gw", "cms-gateway") && issue("bank", "cms-bank");
    return ok;
  }

  auto tls(const std::string& name, const std::string& identity) const -> cms::rpc::MtlsConfig {
    return cms::rpc::MtlsConfig{(dir / (name + ".crt")).string(),
                                (dir / (name + ".key")).string(),
                                (dir / "ca.crt").string(),
                                30,
                                {},
                                identity};
  }
};

}  // namespace

#include "auth_service_live_test.inc"
#include "auth_service_grpc_test.inc"

int main() {
  if (sodium_init() < 0) {
    std::cerr << "libsodium initialization failed\n";
    return 1;
  }
  test_utilities();
  test_json_and_webauthn_parse();
  test_attestation_format_policy();
  test_seal_decode();
  test_outbox_config();
  test_otlp_runtime();
  test_oidc_id_token_verify();
  const char* dsn = std::getenv("CMS_AUTH_SERVICE_DSN");
  if (dsn == nullptr || std::string_view(dsn).empty()) {
    dsn = std::getenv("CMS_WAVE2_AUTH_DSN");
  }
  if (dsn != nullptr && std::string_view(dsn).size() > 0) {
    run_live_db_tests(dsn);
  } else {
    std::cout << "CMS_AUTH_SERVICE_DSN/CMS_WAVE2_AUTH_DSN not set; skipped live PG and gRPC tests\n";
  }
  if (g_failures > 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "All cms_auth_service tests passed\n";
  return 0;
}
