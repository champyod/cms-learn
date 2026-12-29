#include <algorithm>
#include <array>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <netinet/in.h>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include <openssl/ssl.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>

#include <cms/authz/policy.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/cache/l1_valkey.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/obs/observability.hpp>
#include <cms/rpc/mtls_metadata.hpp>
#include <cms/store/garage_keys.hpp>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view label, int line) {
  if (!condition) {
    std::cerr << "FAIL [line " << line << "]: " << label << '\n';
    ++g_failures;
  }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

auto make_key_bytes(std::uint8_t fill) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::uint8_t>(fill + static_cast<std::uint8_t>(i));
  }
  return bytes;
}

auto from_hex(std::string_view hex) -> std::vector<std::uint8_t> {
  auto val = [](char ch) -> std::uint8_t {
    if (ch >= '0' && ch <= '9') {
      return static_cast<std::uint8_t>(ch - '0');
    }
    return static_cast<std::uint8_t>(10 + (ch - 'a'));
  };
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    const auto hi = static_cast<unsigned int>(val(hex[i]));
    const auto lo = static_cast<unsigned int>(val(hex[i + 1]));
    out.push_back(static_cast<std::uint8_t>((hi << 4U) | lo));
  }
  return out;
}

auto find_streams_json(const std::filesystem::path& start) -> std::optional<std::filesystem::path> {
  std::error_code ec;
  auto current = std::filesystem::absolute(start, ec);
  if (ec) {
    return std::nullopt;
  }
  for (int depth = 0; depth < 10; ++depth) {
    auto candidate = current / "deploy" / "nats" / "streams.json";
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate;
    }
    const auto parent = current.parent_path();
    if (parent == current) {
      break;
    }
    current = parent;
  }
  return std::nullopt;
}

void test_envelope_sealer() {
  const auto k1_bytes = make_key_bytes(0x10);
  const auto k2_bytes = make_key_bytes(0x40);
  const auto k1 = cms::crypto::MasterKey::from_bytes("mk-2026-01", k1_bytes);
  CHECK(k1.has_value());
  CHECK(!cms::crypto::MasterKey::from_bytes("bad|id", k1_bytes).has_value());
  CHECK(!cms::crypto::MasterKey::from_bytes("short", std::vector<std::uint8_t>{1, 2, 3}).has_value());

  const auto dup_ring = cms::crypto::MasterKeyRing::create(*k1, *k1);
  CHECK(!dup_ring.has_value());

  const auto ring1 = cms::crypto::MasterKeyRing::create(*k1);
  CHECK(ring1.has_value());
  const cms::crypto::EnvelopeSealer sealer1{*ring1};

  const std::string secret_value = "super-sensitive-totp-seed-XYZ987";
  const auto sealed = sealer1.seal("totp.user.42", 1, secret_value);
  CHECK(sealed.has_value());
  CHECK(sealed->wrapped_dek.size() == cms::crypto::WRAPPED_DEK_BYTES);
  CHECK(sealed->dek_nonce.size() == cms::crypto::NONCE_BYTES);
  CHECK(sealed->value_nonce.size() == cms::crypto::NONCE_BYTES);
  CHECK(sealed->master_key_id == "mk-2026-01");

  const auto opened = sealer1.open_string(*sealed);
  CHECK(opened.has_value() && *opened == secret_value);

  const auto sealed_empty = sealer1.seal("empty.secret", 1, std::string_view{""});
  CHECK(sealed_empty.has_value());
  const auto opened_empty = sealer1.open_string(*sealed_empty);
  CHECK(opened_empty.has_value() && opened_empty->empty());

  auto swapped_key = *sealed;
  swapped_key.secret_key = "totp.user.99";
  const auto swap_key_res = sealer1.open_string(swapped_key);
  CHECK(!swap_key_res.has_value());
  CHECK(swap_key_res.error().message.find(secret_value) == std::string::npos);

  auto swapped_ver = *sealed;
  swapped_ver.key_version = 2;
  CHECK(!sealer1.open_string(swapped_ver).has_value());

  auto tampered_cipher = *sealed;
  tampered_cipher.ciphertext[0] ^= 0xFFU;
  CHECK(!sealer1.open_string(tampered_cipher).has_value());

  const auto k2 = cms::crypto::MasterKey::from_bytes("mk-2026-02", k2_bytes);
  CHECK(k2.has_value());
  const auto dual_ring = cms::crypto::MasterKeyRing::create(*k2, *k1);
  CHECK(dual_ring.has_value());
  const cms::crypto::EnvelopeSealer dual_sealer{*dual_ring};

  const auto open_old_with_dual = dual_sealer.open_string(*sealed);
  CHECK(open_old_with_dual.has_value() && *open_old_with_dual == secret_value);

  const auto rewrapped = dual_sealer.rewrap_dek(*sealed);
  CHECK(rewrapped.has_value());
  CHECK(rewrapped->master_key_id == "mk-2026-02");
  CHECK(rewrapped->dek_nonce != sealed->dek_nonce);
  CHECK(rewrapped->value_nonce != sealed->value_nonce);

  const auto k2_only_ring = cms::crypto::MasterKeyRing::create(*k2);
  CHECK(k2_only_ring.has_value());
  const cms::crypto::EnvelopeSealer sealer2{*k2_only_ring};
  const auto open_after_retire = sealer2.open_string(*rewrapped);
  CHECK(open_after_retire.has_value() && *open_after_retire == secret_value);
  CHECK(!sealer2.open_string(*sealed).has_value());

  auto swapped_after_rotate = *rewrapped;
  swapped_after_rotate.master_key_id = "mk-2026-01";
  CHECK(!dual_sealer.open_string(swapped_after_rotate).has_value());
}

void test_paseto_v4_public() {
  // Reference vectors independently computed with Python + libsodium.so against exact PASETO v4.public PAE + Ed25519.
  const auto seed = from_hex("707172737475767778797a7b7c7d7e7f808182838485868788898a8b8c8d8e8f");
  const auto expected_pk =
      from_hex("1ce56a48c82ff99162a14bc544612674e5d61fb9317e65d4055780fdbcb4dc35");
  const auto kp = cms::crypto::Ed25519Keypair::from_seed(seed);
  CHECK(kp.has_value());
  CHECK(std::equal(kp->public_key().begin(), kp->public_key().end(), expected_pk.begin(),
                   expected_pk.end()));

  const std::string_view vec_empty =
      "v4.public.3xfRMAaeb-tKscesuXRpM6JowRDsIZg-9KRus6cBgT7uOYnnIYJj4IOe5NTUSvBgCfhJtpTFuJWC-ZfZtpC_AQ";
  const auto signed_empty = cms::crypto::paseto_v4_public_sign(kp->secret_key(), "");
  CHECK(signed_empty.has_value() && *signed_empty == vec_empty);
  const auto verified_empty = cms::crypto::paseto_v4_public_verify(kp->public_key(), vec_empty);
  CHECK(verified_empty.has_value() && verified_empty->message.empty() &&
        verified_empty->footer.empty());

  const std::string_view vec_msg_text =
      R"({"data":"this is a signed message","exp":"2022-01-01T00:00:00+00:00"})";
  const std::string_view vec_msg =
      "v4.public.eyJkYXRhIjoidGhpcyBpcyBhIHNpZ25lZCBtZXNzYWdlIiwiZXhwIjoiMjAyMi0wMS0wMVQwMDowMDowMCswMDowMCJ9gp61GSri0DCF7YaW5ArnMywaLRdHGSnCuS-L8CQQJG0U3qRRPmvwwpMp3TDST9voFecWbaYWQoixQfoSVPBYAQ";
  const auto signed_msg = cms::crypto::paseto_v4_public_sign(kp->secret_key(), vec_msg_text);
  CHECK(signed_msg.has_value() && *signed_msg == vec_msg);
  const auto verified_msg = cms::crypto::paseto_v4_public_verify(kp->public_key(), vec_msg);
  CHECK(verified_msg.has_value() && verified_msg->message == vec_msg_text);

  const std::string_view vec_footer =
      "v4.public.eyJkYXRhIjoidGhpcyBpcyBhIHNpZ25lZCBtZXNzYWdlIiwiZXhwIjoiMjAyMi0wMS0wMVQwMDowMDowMCswMDowMCJ98dK72EQu512tytmbBDwu_xibKziiP7Y1LuSrNw_zthzFtlFcda7YMR-G-hKCvQ8KHmIie-ccWnxHoldUkyweCQ.eyJraWQiOiJrMSJ9";
  const auto signed_footer = cms::crypto::paseto_v4_public_sign(
      kp->secret_key(), vec_msg_text, R"({"kid":"k1"})", "cms-v4-imp");
  CHECK(signed_footer.has_value() && *signed_footer == vec_footer);
  CHECK(cms::crypto::paseto_v4_public_verify(kp->public_key(), vec_footer, "cms-v4-imp")
            .has_value());
  CHECK(!cms::crypto::paseto_v4_public_verify(kp->public_key(), vec_footer, "wrong-imp")
             .has_value());

  const std::int64_t now = 1766400000;
  const cms::crypto::AssertionClaims claims{
      .iss = "cms-auth",
      .aud = "cms-bank",
      .sub = "user-123",
      .actor_kind = "admin",
      .caps = {"content:read", "content:write"},
      .iat = now,
      .exp = now + 60,
      .jti = "0194b123-4567-7000-8000-000000000001",
      .peer_san = "spiffe://cms.internal/gateway",
      .kid = "auth-ed25519-1",
  };
  const auto token = cms::crypto::mint_assertion(*kp, claims);
  CHECK(token.has_value());

  const cms::crypto::VerifyAssertionOptions ok_opts{
      .expected_audience = "cms-bank",
      .expected_peer_san = "spiffe://cms.internal/gateway",
      .expected_issuer = "cms-auth",
      .now_epoch_seconds = now + 10,
      .implicit_assertion = {},
  };
  const auto verified = cms::crypto::verify_assertion(kp->public_key(), *token, ok_opts);
  CHECK(verified.has_value());
  CHECK(verified->sub == "user-123");
  CHECK(verified->caps.size() == 2);

  auto tampered = *token;
  tampered[12] = tampered[12] == 'A' ? 'B' : 'A';
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), tampered, ok_opts).has_value());

  auto wrong_aud = ok_opts;
  wrong_aud.expected_audience = "cms-classroom";
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *token, wrong_aud).has_value());

  auto wrong_san = ok_opts;
  wrong_san.expected_peer_san = "spiffe://cms.internal/other";
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *token, wrong_san).has_value());

  auto expired = ok_opts;
  expired.now_epoch_seconds = now + 66;
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *token, expired).has_value());

  auto within_skew = ok_opts;
  within_skew.now_epoch_seconds = now + 62;
  CHECK(cms::crypto::verify_assertion(kp->public_key(), *token, within_skew).has_value());

  auto bad_skew = ok_opts;
  bad_skew.max_clock_skew_seconds = 6;
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *token, bad_skew).has_value());

  auto long_ttl = claims;
  long_ttl.exp = now + 301;
  CHECK(!cms::crypto::mint_assertion(*kp, long_ttl).has_value());

  const auto raw_long = cms::crypto::paseto_v4_public_sign(
      kp->secret_key(),
      R"({"actor_kind":"admin","aud":"cms-bank","caps":[],"exp":1766400301,"iat":1766400000,"iss":"cms-auth","jti":"j1","kid":"k1","peer_san":"spiffe://cms.internal/gateway","sub":"u1"})",
      R"({"kid":"k1"})");
  CHECK(raw_long.has_value());
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *raw_long, ok_opts).has_value());

  const auto raw_neg_iat_wrap = cms::crypto::paseto_v4_public_sign(
      kp->secret_key(),
      R"({"actor_kind":"admin","aud":"cms-bank","caps":[],"exp":100,"iat":-9223372036854775808,"iss":"cms-auth","jti":"j1","kid":"k1","peer_san":"spiffe://cms.internal/gateway","sub":"u1"})",
      R"({"kid":"k1"})");
  CHECK(raw_neg_iat_wrap.has_value());
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *raw_neg_iat_wrap, ok_opts).has_value());

  const auto raw_nul = cms::crypto::paseto_v4_public_sign(
      kp->secret_key(),
      R"({"actor_kind":"admin","aud":"cms-bank","caps":[],"exp":1766400060,"iat":1766400000,"iss":"cms-auth","jti":"j\u00001","kid":"k1","peer_san":"spiffe://cms.internal/gateway","sub":"u1"})",
      R"({"kid":"k1"})");
  CHECK(raw_nul.has_value());
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *raw_nul, ok_opts).has_value());

  auto too_many_caps = claims;
  too_many_caps.caps.assign(129, "content:read");
  CHECK(!cms::crypto::mint_assertion(*kp, too_many_caps).has_value());

  std::string huge_token{"v4.public."};
  huge_token.append(17000, 'A');
  CHECK(!cms::crypto::paseto_v4_public_verify(kp->public_key(), huge_token).has_value());

  // ADR 0087: step_up_exp and auth_method round-trip, default 0, and validation.
  CHECK(verified->step_up_exp == 0);
  CHECK(verified->auth_method.empty());
  CHECK(!cms::crypto::has_valid_step_up(*verified, now + 10));

  cms::crypto::PasetoClaims elevated = claims;
  elevated.step_up_exp = now + 55;
  elevated.auth_method = "webauthn";
  const auto elevated_token = cms::crypto::mint_assertion(*kp, elevated);
  CHECK(elevated_token.has_value());
  auto step_opts = ok_opts;
  step_opts.require_step_up = true;
  const auto elevated_verified =
      cms::crypto::verify_assertion(kp->public_key(), *elevated_token, step_opts);
  CHECK(elevated_verified.has_value());
  CHECK(elevated_verified->step_up_exp == now + 55);
  CHECK(elevated_verified->auth_method == "webauthn");
  CHECK(cms::crypto::has_valid_step_up(*elevated_verified, now + 10));
  CHECK(!cms::crypto::has_valid_step_up(*elevated_verified, now + 55));

  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *token, step_opts).has_value());

  auto neg_step = claims;
  neg_step.step_up_exp = -1;
  CHECK(!cms::crypto::mint_assertion(*kp, neg_step).has_value());

  const auto raw_bad_step = cms::crypto::paseto_v4_public_sign(
      kp->secret_key(),
      R"({"actor_kind":"admin","aud":"cms-bank","auth_method":"totp","caps":[],"exp":1766400060,"iat":1766400000,"iss":"cms-auth","jti":"j1","kid":"k1","peer_san":"spiffe://cms.internal/gateway","step_up_exp":"not-an-int","sub":"u1"})",
      R"({"kid":"k1"})");
  CHECK(raw_bad_step.has_value());
  CHECK(!cms::crypto::verify_assertion(kp->public_key(), *raw_bad_step, ok_opts).has_value());
}

void test_authz_policy() {
  using cms::authz::ActorContext;
  using cms::authz::ActorKind;
  using cms::authz::Capability;
  using cms::authz::CapabilityMask;
  using cms::authz::ClassroomResource;
  using cms::authz::TaskResource;

  CHECK(cms::authz::CAPABILITY_COUNT == 19);
  CHECK(cms::authz::parse_capability("classroom:read").has_value());
  CHECK(cms::authz::parse_capability("classroom:manage").has_value());
  CHECK(cms::authz::parse_capability("similarity:review").has_value());
  CHECK(!cms::authz::parse_capability("wildcard:*").has_value());
  CHECK(cms::authz::actor_kind_to_string(ActorKind::learner) == "learner");
  CHECK(cms::authz::actor_kind_to_string(ActorKind::teacher) == "teacher");
  CHECK(cms::authz::parse_actor_kind("teacher").has_value() &&
        *cms::authz::parse_actor_kind("teacher") == ActorKind::teacher);
  CHECK(!cms::authz::parse_actor_kind("Teacher").has_value());

  const auto principal_caps =
      cms::authz::parse_capability_mask(std::vector<std::string>{"content:read", "content:write", "infra:write"});
  const auto token_scopes =
      cms::authz::parse_capability_mask(std::vector<std::string>{"content:read", "audit:read"});
  CHECK(principal_caps.has_value() && token_scopes.has_value());
  const auto effective = cms::authz::effective_capabilities(*principal_caps, *token_scopes);
  CHECK(effective.has(Capability::content_read));
  CHECK(!effective.has(Capability::content_write));
  CHECK(!effective.has(Capability::audit_read));
  CHECK(CapabilityMask::from_bits(~std::uint64_t{0}).bits() == CapabilityMask::all().bits());

  ActorContext learner{
      .principal_id = "u-1",
      .kind = ActorKind::learner,
      .effective_caps = effective,
      .step_up_elevated = false,
      .service_name = {},
      .org_memberships = {"org-a"},
      .classroom_memberships = {"cls-1"},
      .managed_classrooms = {},
  };
  const TaskResource draft_task{
      .task_id = "t-1",
      .organization_id = "org-a",
      .is_published = false,
      .owner_id = "u-9",
      .classroom_ids = {"cls-1"},
  };
  const TaskResource secret_task{
      .task_id = "t-2",
      .organization_id = "org-b",
      .is_published = false,
      .owner_id = "u-9",
      .classroom_ids = {"cls-9"},
  };
  CHECK(cms::authz::can_access_task(learner, draft_task, false));
  CHECK(!cms::authz::can_access_task(learner, draft_task, true));
  CHECK(!cms::authz::can_access_task(learner, secret_task, false));

  CapabilityMask admin_caps;
  admin_caps.grant(Capability::infra_write);
  admin_caps.grant(Capability::content_publish);
  admin_caps.grant(Capability::classroom_manage);
  ActorContext admin{
      .principal_id = "admin-1",
      .kind = ActorKind::admin,
      .effective_caps = admin_caps,
      .step_up_elevated = false,
      .service_name = {},
      .org_memberships = {"org-a"},
      .classroom_memberships = {},
      .managed_classrooms = {},
  };
  CHECK(!cms::authz::can_perform_privileged_control(admin, Capability::infra_write));
  admin.step_up_elevated = true;
  CHECK(cms::authz::can_perform_privileged_control(admin, Capability::infra_write));
  CHECK(!cms::authz::can_certify_task(admin));

  const ClassroomResource cls_a{
      .classroom_id = "cls-a", .organization_id = "org-a", .requires_manage = true};
  const ClassroomResource cls_b{
      .classroom_id = "cls-b", .organization_id = "org-b", .requires_manage = true};
  const ClassroomResource cls_no_org{
      .classroom_id = "cls-c", .organization_id = {}, .requires_manage = true};
  const TaskResource no_org_task{
      .task_id = "t-no-org",
      .organization_id = {},
      .is_published = false,
      .owner_id = "other",
      .classroom_ids = {},
  };
  CHECK(cms::authz::can_access_classroom(admin, cls_a));
  CHECK(!cms::authz::can_access_classroom(admin, cls_b));
  CHECK(!cms::authz::can_access_classroom(admin, cls_no_org));
  CHECK(!cms::authz::can_access_task(admin, no_org_task, true));

  CapabilityMask judge_caps;
  judge_caps.grant(Capability::content_publish);
  ActorContext judge_svc{
      .principal_id = "svc-judge",
      .kind = ActorKind::service,
      .effective_caps = judge_caps,
      .step_up_elevated = false,
      .service_name = "judge",
      .org_memberships = {},
      .classroom_memberships = {},
      .managed_classrooms = {},
  };
  ActorContext gateway_svc = judge_svc;
  gateway_svc.service_name = "gateway";
  CHECK(cms::authz::can_certify_task(judge_svc));
  CHECK(!cms::authz::can_certify_task(gateway_svc));
  CapabilityMask generator_caps;
  generator_caps.grant(Capability::content_read);
  generator_caps.grant(Capability::content_write);
  generator_caps.grant(Capability::generation_write);
  ActorContext generator_svc = judge_svc;
  generator_svc.service_name = "generator";
  generator_svc.effective_caps = generator_caps;
  CHECK(cms::authz::can_certify_task(generator_svc));
  CapabilityMask generator_publish_only;
  generator_publish_only.grant(Capability::content_publish);
  ActorContext generator_with_publish = generator_svc;
  generator_with_publish.effective_caps = generator_publish_only;
  CHECK(!cms::authz::can_certify_task(generator_with_publish));

  // Wave 7 teacher: human staff, never the machine service bypass.
  CapabilityMask teacher_caps;
  teacher_caps.grant(Capability::content_read);
  teacher_caps.grant(Capability::content_write);
  teacher_caps.grant(Capability::content_publish);
  teacher_caps.grant(Capability::classroom_read);
  teacher_caps.grant(Capability::classroom_manage);
  ActorContext teacher{
      .principal_id = "teacher-1",
      .kind = ActorKind::teacher,
      .effective_caps = teacher_caps,
      .step_up_elevated = false,
      .service_name = {},
      .org_memberships = {"org-a"},
      .classroom_memberships = {},
      .managed_classrooms = {"cls-1"},
  };
  CHECK(!cms::authz::can_certify_task(teacher));
  CHECK(!cms::authz::can_perform_privileged_control(teacher, Capability::content_publish));
  CHECK(cms::authz::can_access_classroom(
      teacher, ClassroomResource{.classroom_id = "cls-1", .organization_id = "org-a", .requires_manage = true}));
  CHECK(!cms::authz::can_access_classroom(
      teacher, ClassroomResource{.classroom_id = "cls-other", .organization_id = "org-b", .requires_manage = true}));
  CHECK(cms::authz::can_access_task(teacher, draft_task, false));
  CHECK(!cms::authz::can_access_task(teacher, draft_task, true));
  CHECK(!cms::authz::can_access_task(teacher, secret_task, false));
  CHECK(!cms::authz::can_access_task(teacher, secret_task, true));
  const TaskResource org_published_task{
      .task_id = "t-org",
      .organization_id = "org-a",
      .is_published = true,
      .owner_id = "u-9",
      .classroom_ids = {},
  };
  CHECK(cms::authz::can_access_task(teacher, org_published_task, false));
  CHECK(!cms::authz::can_access_task(teacher, org_published_task, true));
  teacher.classroom_memberships = {"cls-1"};
  CHECK(cms::authz::can_access_task(teacher, draft_task, false));
  CHECK(!cms::authz::can_access_task(teacher, draft_task, true));
  // Only the machine service actor keeps the bypass.
  ActorContext service_bypass{
      .principal_id = "svc-bank",
      .kind = ActorKind::service,
      .effective_caps = teacher_caps,
      .step_up_elevated = false,
      .service_name = "bank",
      .org_memberships = {},
      .classroom_memberships = {},
      .managed_classrooms = {},
  };
  CHECK(cms::authz::can_access_task(service_bypass, secret_task, false));
  CHECK(cms::authz::can_access_task(service_bypass, secret_task, true));
  CHECK(cms::authz::can_access_classroom(
      service_bypass, ClassroomResource{.classroom_id = "cls-x", .organization_id = "org-x", .requires_manage = false}));
}

void test_observability() {
  const auto generated = cms::obs::generate_trace_context(true);
  CHECK(generated.has_value() && generated->is_valid());
  const auto header = generated->format_traceparent();
  const auto parsed = cms::obs::parse_traceparent(header);
  CHECK(parsed.has_value() && parsed->trace_id == generated->trace_id &&
        parsed->span_id == generated->span_id && parsed->trace_flags == 1);

  CHECK(!cms::obs::parse_traceparent("00-00000000000000000000000000000000-1111111111111111-01")
             .has_value());
  CHECK(!cms::obs::parse_traceparent("00-11111111111111111111111111111111-0000000000000000-01")
             .has_value());
  CHECK(!cms::obs::parse_traceparent("01-11111111111111111111111111111111-1111111111111111-01")
             .has_value());
  CHECK(!cms::obs::parse_traceparent("00-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA-1111111111111111-01")
             .has_value());

  std::ostringstream oss;
  auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(oss);
  auto logger = cms::obs::make_json_logger("cms-bank", sink);
  const cms::obs::LogFields fields{
      .service = "cms-bank",
      .trace_id = generated->trace_id,
      .span_id = generated->span_id,
      .request_id = "req-1",
      .extra = {
          {"password", "hunter2"},
          {"Authorization", "Bearer abc"},
          {"api-key", "sk-123"},
          {"safe_field", "ok"},
          {"set-cookie", "sid=xyz"},
          {"x-cms-assertion", "tok-assert"},
          {"passwd", "pw2"},
          {"db_credential", "cred3"},
          {"signing_key", "sk-sign"},
          {"csrf_token_val", "csrf4"},
          {"session_id", "sess5"},
      },
  };
  cms::obs::log_json(*logger, spdlog::level::info, "request handled", fields);
  const auto output = oss.str();
  CHECK(output.find("\"ts\":\"") != std::string::npos);
  CHECK(output.find("\"level\":\"info\"") != std::string::npos);
  CHECK(output.find("\"service\":\"cms-bank\"") != std::string::npos);
  CHECK(output.find("\"trace_id\":\"" + generated->trace_id + "\"") != std::string::npos);
  CHECK(output.find("\"span_id\":\"" + generated->span_id + "\"") != std::string::npos);
  CHECK(output.find("\"request_id\":\"req-1\"") != std::string::npos);
  CHECK(output.find("\"msg\":\"request handled\"") != std::string::npos);
  CHECK(output.find("hunter2") == std::string::npos);
  CHECK(output.find("Bearer abc") == std::string::npos);
  CHECK(output.find("sk-123") == std::string::npos);
  CHECK(output.find("sid=xyz") == std::string::npos);
  CHECK(output.find("tok-assert") == std::string::npos);
  CHECK(output.find("pw2") == std::string::npos);
  CHECK(output.find("cred3") == std::string::npos);
  CHECK(output.find("sk-sign") == std::string::npos);
  CHECK(output.find("csrf4") == std::string::npos);
  CHECK(output.find("sess5") == std::string::npos);
  CHECK(output.find("[REDACTED]") != std::string::npos);
  CHECK(output.find("\"safe_field\":\"ok\"") != std::string::npos);

  oss.str("");
  oss.clear();
  logger->log(spdlog::level::info, spdlog::string_view_t{"{fake\ninjected"});
  const auto injected = oss.str();
  CHECK(injected.find("\"msg\":\"{fake\\ninjected\"") != std::string::npos);
  CHECK(injected.find('\n') == injected.size() - 1);

  oss.str("");
  oss.clear();
  logger->set_level(spdlog::level::warn);
  cms::obs::log_json(*logger, spdlog::level::debug, "suppressed", fields);
  CHECK(oss.str().empty());

  cms::obs::SpanQueue queue{3};
  for (int i = 0; i < 5; ++i) {
    const bool pushed = queue.try_push(cms::obs::SpanRecord{
        .name = "s" + std::to_string(i),
        .trace_id = {},
        .span_id = {},
        .parent_span_id = {},
    });
    CHECK(pushed == (i < 3));
  }
  CHECK(queue.size() == 3);
  CHECK(queue.dropped_count() == 2);
  CHECK(queue.try_pop().has_value());
  CHECK(queue.size() == 2);
}

void test_mtls_metadata() {
  const auto dir = std::filesystem::temp_directory_path() / "cms_wave1_mtls_test";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const auto cert = dir / "cert.pem";
  const auto key = dir / "key.pem";
  const auto ca = dir / "ca.pem";
  const auto empty_file = dir / "empty.pem";
  {
    std::ofstream{cert} << "CERTDATA";
    std::ofstream{key} << "KEYDATA";
    std::ofstream{ca} << "CADATA";
    std::ofstream{empty_file};
  }

  const cms::rpc::MtlsConfig valid_cfg{
      .cert_path = cert.string(),
      .key_path = key.string(),
      .ca_bundle_path = ca.string(),
      .refresh_interval_seconds = 300,
      .allowed_peer_sans = {"spiffe://cms.internal/gateway"},
      .identity = "cms-gateway",
  };
  CHECK(cms::rpc::validate_mtls_config(valid_cfg).has_value());

  auto bad_cfg = valid_cfg;
  bad_cfg.key_path = empty_file.string();
  bad_cfg.refresh_interval_seconds = 10;
  bad_cfg.allowed_peer_sans.clear();
  const auto bad_res = cms::rpc::validate_mtls_config(bad_cfg);
  CHECK(!bad_res.has_value());
  CHECK(bad_res.error().message.find("key_path") != std::string::npos);
  CHECK(bad_res.error().message.find("refresh_interval_seconds") != std::string::npos);
  CHECK(bad_res.error().message.find("allowed_peer_sans") != std::string::npos);

  CHECK(cms::rpc::verify_peer_san_binding("spiffe://cms.internal/gateway",
                                          "spiffe://cms.internal/gateway",
                                          valid_cfg.allowed_peer_sans)
            .has_value());
  CHECK(!cms::rpc::verify_peer_san_binding("spiffe://cms.internal/gateway",
                                           "spiffe://cms.internal/evil",
                                           valid_cfg.allowed_peer_sans)
             .has_value());
  CHECK(!cms::rpc::verify_peer_san_binding("spiffe://cms.internal/evil",
                                           "spiffe://cms.internal/evil",
                                           valid_cfg.allowed_peer_sans)
             .has_value());

  const auto bad_meta = cms::rpc::validate_rpc_metadata(cms::rpc::RpcMetadata{});
  CHECK(!bad_meta.has_value());
  CHECK(bad_meta.error().message.find("x-cms-assertion") != std::string::npos);
  CHECK(bad_meta.error().message.find("x-request-id") != std::string::npos);
  CHECK(bad_meta.error().message.find("traceparent") != std::string::npos);

  std::filesystem::remove_all(dir, ec);
}

class FakePublisher final : public cms::bus::BusPublisher {
 public:
  int fail_remaining{0};
  std::vector<std::string> subjects;

  [[nodiscard]] auto publish(
      std::string_view subject,
      std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> /*payload*/) -> cms::Result<void> override {
    subjects.emplace_back(subject);
    if (headers.size() != 4) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::invalid_argument, "missing wire headers"));
    }
    if (fail_remaining > 0) {
      --fail_remaining;
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::unavailable, "nats temporarily down"));
    }
    return {};
  }
};

void test_nats_bus(const char* argv0) {
  auto manifest_path = find_streams_json(std::filesystem::current_path());
  if (!manifest_path && argv0 != nullptr) {
    manifest_path = find_streams_json(std::filesystem::path{argv0}.parent_path());
  }
  CHECK(manifest_path.has_value());
  if (manifest_path.has_value()) {
    const auto manifest = cms::bus::load_streams_manifest(manifest_path->string());
    CHECK(manifest.has_value());
    CHECK(manifest->streams.size() == 5);
    for (const auto& stream : manifest->streams) {
      CHECK(!stream.allow_rollup_hdrs);
      if (stream.retention == "workqueue") {
        CHECK(stream.discard == "new");
      }
    }
    std::ifstream raw_in{*manifest_path};
    std::ostringstream raw_buf;
    raw_buf << raw_in.rdbuf();
    auto bad_retention = raw_buf.str();
    const auto pos = bad_retention.find("\"workqueue\"");
    CHECK(pos != std::string::npos);
    if (pos != std::string::npos) {
      bad_retention.replace(pos, 11, "\"workque\"");
      CHECK(!cms::bus::parse_streams_manifest(bad_retention).has_value());
    }
    auto bad_hb = raw_buf.str();
    const auto hb_pos = bad_hb.find("60000000000");
    CHECK(hb_pos != std::string::npos);
    if (hb_pos != std::string::npos) {
      bad_hb.replace(hb_pos, 11, "90000000000");
      CHECK(!cms::bus::parse_streams_manifest(bad_hb).has_value());
    }
  }

  const auto hb = cms::bus::heartbeat_interval_ns(180000000000LL);
  CHECK(hb.has_value() && *hb == 60000000000LL);
  CHECK(!cms::bus::heartbeat_interval_ns(2).has_value());

  const auto trace = cms::obs::generate_trace_context(true);
  CHECK(trace.has_value());
  const auto dlq = cms::bus::dlq_subject_for_stream("CMS_JUDGE_JOBS");
  CHECK(dlq.has_value() && *dlq == "cms.dlq.judge.jobs");

  FakePublisher pub;
  pub.fail_remaining = 3;
  cms::bus::OutboxRelay relay{pub, cms::bus::RelayPolicy{
                                       .max_deliver = 3,
                                       .base_backoff_ms = 100,
                                       .max_backoff_ms = 250,
                                   }};
  cms::bus::OutboxEntry entry{
      .id = "0194b123-0000-7000-8000-000000000001",
      .stream_name = "CMS_JUDGE_JOBS",
      .subject = "cms.judge.jobs.submission",
      .proto_type = "cms.v1.JudgeJob",
      .payload = {1, 2, 3},
      .request_id = "req-1",
      .traceparent = trace->format_traceparent(),
      .last_error = {},
  };

  const auto r1 = relay.process_one(entry, 1000);
  CHECK(r1.has_value() && *r1 == cms::bus::RelayOutcome::retry_scheduled);
  CHECK(entry.attempts == 1 && entry.next_attempt_epoch_ms == 1100);

  const auto skip = relay.process_one(entry, 1050);
  CHECK(skip.has_value() && *skip == cms::bus::RelayOutcome::skipped);

  const auto r2 = relay.process_one(entry, 1100);
  CHECK(r2.has_value() && *r2 == cms::bus::RelayOutcome::retry_scheduled);
  CHECK(entry.attempts == 2 && entry.next_attempt_epoch_ms == 1300);

  const auto r3 = relay.process_one(entry, 1300);
  CHECK(r3.has_value() && *r3 == cms::bus::RelayOutcome::dead_lettered);
  CHECK(entry.dead_lettered);
  CHECK(pub.subjects.back() == "cms.dlq.judge.jobs");
}

void test_l1_cache() {
  const auto bad_valkey = cms::cache::validate_valkey_config(cms::cache::ValkeyConfig{});
  CHECK(!bad_valkey.has_value());
  CHECK(bad_valkey.error().message.find("host") != std::string::npos);
  CHECK(bad_valkey.error().message.find("port") != std::string::npos);

  const auto key = cms::cache::format_cache_key("bank.task", "two-sum");
  CHECK(key.has_value() && *key == "cms:bank.task:two-sum");
  CHECK(!cms::cache::format_cache_key("bad:ns", "k").has_value());

  cms::cache::L1Cache cache{2};
  cache.put("bank.task", "a", "1", std::chrono::seconds{60});
  cache.put("bank.task", "b", "2", std::chrono::seconds{60});
  CHECK(cache.get("bank.task", "a") == "1");
  cache.put("bank.track", "c", "3", std::chrono::seconds{60});
  CHECK(!cache.get("bank.task", "b").has_value());
  CHECK(cache.get("bank.task", "a") == "1");
  CHECK(cache.get("bank.track", "c") == "3");

  cache.put("bank.task", "ttl", "soon", std::chrono::seconds{1});
  std::this_thread::sleep_for(std::chrono::milliseconds{1100});
  CHECK(!cache.get("bank.task", "ttl").has_value());

  cache.put("bank.task", "x", "10", std::chrono::seconds{60});
  cache.put("auth.jwks", "k1", "pub", std::chrono::seconds{60});
  CHECK(cache.invalidate_namespace("bank.task") == 1);
  CHECK(cache.get("auth.jwks", "k1") == "pub");
  cache.flush_all();
  CHECK(cache.size() == 0);

  std::atomic<bool> ok{true};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&cache, &ok, t]() {
      for (int i = 0; i < 100; ++i) {
        cache.put("t", "k" + std::to_string((t * 100) + i), "v", std::chrono::seconds{60});
        const auto got = cache.get("t", "k" + std::to_string((t * 100) + i));
        if (got.has_value() && *got != "v") {
          ok.store(false, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto& th : threads) {
    th.join();
  }
  CHECK(ok.load(std::memory_order_relaxed));
}

void test_garage_keys() {
  const auto bad_garage = cms::store::validate_garage_config(cms::store::GarageConfig{
      .endpoint = {},
      .region = {},
      .bucket = {},
      .access_key_id = {},
      .secret_access_key = "do-not-print-this-secret",
  });
  CHECK(!bad_garage.has_value());
  CHECK(bad_garage.error().message.find("endpoint") != std::string::npos);
  CHECK(bad_garage.error().message.find("do-not-print-this-secret") == std::string::npos);

  const auto digest = cms::store::sha256_hex(std::string_view{"abc"});
  CHECK(digest == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(cms::store::verify_digest(std::string_view{"abc"}, digest));
  CHECK(!cms::store::verify_digest(std::string_view{"abd"}, digest));

  const auto key = cms::store::format_content_addressed_key(digest);
  CHECK(key.has_value());
  CHECK(*key == "sha256/ba/78/ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(!cms::store::format_content_addressed_key("not-a-digest").has_value());

  std::uint64_t total = 0;
  CHECK(cms::store::validate_archive_entry(
            cms::store::ArchiveEntry{.path = "tests/1.in", .uncompressed_size_bytes = 128}, total,
            256)
            .has_value());
  CHECK(total == 128);
  CHECK(!cms::store::validate_archive_entry(
             cms::store::ArchiveEntry{.path = "../escape", .uncompressed_size_bytes = 1}, total,
             256)
             .has_value());
  CHECK(!cms::store::validate_archive_entry(
             cms::store::ArchiveEntry{.path = "/abs/path", .uncompressed_size_bytes = 1}, total,
             256)
             .has_value());
  CHECK(!cms::store::validate_archive_entry(
             cms::store::ArchiveEntry{.path = std::string{"a\0b", 3}, .uncompressed_size_bytes = 1},
             total, 256)
             .has_value());
  CHECK(!cms::store::validate_archive_entry(
             cms::store::ArchiveEntry{
                 .path = "link", .uncompressed_size_bytes = 1, .is_symlink = true},
             total, 256)
             .has_value());
  CHECK(!cms::store::validate_archive_entry(
             cms::store::ArchiveEntry{.path = "bomb.bin", .uncompressed_size_bytes = 200}, total,
             256)
             .has_value());
  CHECK(total == 128);
}

struct LoopbackCerts {
  std::filesystem::path dir;
  bool ok{false};

  ~LoopbackCerts() {
    std::error_code ec;
    if (!dir.empty()) {
      std::filesystem::remove_all(dir, ec);
    }
  }

  auto generate(std::string_view tag) -> bool {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_w1_" + std::string{tag} + "_" +
           std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return false;
    }
    const auto ca_key = (dir / "ca.key").string();
    const auto ca_crt = (dir / "ca.crt").string();
    const auto srv_key = (dir / "srv.key").string();
    const auto srv_csr = (dir / "srv.csr").string();
    const auto srv_crt = (dir / "srv.crt").string();
    const auto srv_ext = (dir / "srv.ext").string();
    {
      std::ofstream ext{srv_ext};
      ext << "subjectAltName=IP:127.0.0.1,DNS:localhost\nbasicConstraints=CA:FALSE\n";
    }
    auto run = [](const std::string& cmd) { return std::system(cmd.c_str()) == 0; };
    ok = run("openssl genrsa -out " + ca_key + " 2048 >/dev/null 2>&1") &&
         run("openssl req -x509 -new -key " + ca_key + " -out " + ca_crt +
             " -days 2 -subj \"/CN=cms-w1-test-ca\" >/dev/null 2>&1") &&
         run("openssl genrsa -out " + srv_key + " 2048 >/dev/null 2>&1") &&
         run("openssl req -new -key " + srv_key + " -out " + srv_csr +
             " -subj \"/CN=localhost\" >/dev/null 2>&1") &&
         run("openssl x509 -req -in " + srv_csr + " -CA " + ca_crt + " -CAkey " + ca_key +
             " -CAcreateserial -out " + srv_crt + " -days 2 -sha256 -extfile " + srv_ext +
             " >/dev/null 2>&1");
    return ok;
  }

  [[nodiscard]] auto make_server_ctx() const -> SSL_CTX* {
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (ctx == nullptr) {
      return nullptr;
    }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    if (SSL_CTX_use_certificate_chain_file(ctx, (dir / "srv.crt").c_str()) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, (dir / "srv.key").c_str(), SSL_FILETYPE_PEM) != 1) {
      SSL_CTX_free(ctx);
      return nullptr;
    }
    return ctx;
  }
};

auto listen_loopback(std::uint16_t& out_port) -> int {
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return -1;
  }
  int reuse = 1;
  static_cast<void>(::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
      ::listen(fd, 4) != 0) {
    ::close(fd);
    return -1;
  }
  socklen_t len = sizeof(addr);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    ::close(fd);
    return -1;
  }
  out_port = ntohs(addr.sin_port);
  return fd;
}

class FakeConsumerTransport final : public cms::bus::ConsumerTransport {
 public:
  std::vector<cms::bus::NatsMessage> queue;
  int acks{0};
  int naks{0};
  int terms{0};
  int ensured{0};

  auto ensure_consumer(const cms::bus::PullConsumerOptions& /*options*/)
      -> cms::Result<void> override {
    ensured += 1;
    return {};
  }

  auto pull_batch(const cms::bus::PullConsumerOptions& /*options*/)
      -> cms::Result<std::vector<cms::bus::NatsMessage>> override {
    auto out = std::move(queue);
    queue.clear();
    return out;
  }

  auto ack(std::string_view /*reply_subject*/) -> cms::Result<void> override {
    acks += 1;
    return {};
  }

  auto nak(std::string_view /*reply_subject*/, std::chrono::milliseconds /*delay*/)
      -> cms::Result<void> override {
    naks += 1;
    return {};
  }

  auto in_progress(std::string_view /*reply_subject*/) -> cms::Result<void> override {
    return {};
  }

  auto term(std::string_view /*reply_subject*/) -> cms::Result<void> override {
    terms += 1;
    return {};
  }
};

void test_nats_tls_and_consumers(const LoopbackCerts& certs) {
  const auto bad_nats = cms::bus::validate_nats_client_config(cms::bus::NatsClientConfig{
      .host = {},
      .port = 0,
      .tls_enabled = false,
      .require_tls = true,
  });
  CHECK(!bad_nats.has_value());
  CHECK(bad_nats.error().message.find("host") != std::string::npos);
  CHECK(bad_nats.error().message.find("tls_enabled") != std::string::npos);

  const auto valid_ack = cms::bus::parse_jetstream_puback(
      R"({"stream":"CMS_DOMAIN_EVENTS","seq":42,"duplicate":true})");
  CHECK(valid_ack.has_value() && valid_ack->stream == "CMS_DOMAIN_EVENTS" &&
        valid_ack->seq == 42 && valid_ack->duplicate);
  CHECK(!cms::bus::parse_jetstream_puback(
             R"({"error":{"code":503,"description":"maximum messages exceeded"}})")
             .has_value());
  CHECK(!cms::bus::parse_jetstream_puback("").has_value());
  CHECK(cms::bus::parse_delivery_count("$JS.ACK.CMS_DOMAIN_EVENTS.c.3.10.1.0.0") == 3);

  // OutboxRelay::relay_batch must mark published_at strictly after PubAck success.
  const auto trace = cms::obs::generate_trace_context(true);
  CHECK(trace.has_value());
  FakePublisher flaky_pub;
  flaky_pub.fail_remaining = 1;
  cms::bus::OutboxRelay relay{flaky_pub, cms::bus::RelayPolicy{}};
  std::vector<std::string> marked_ids;
  std::vector<std::string> failed_ids;
  auto make_entry = [&trace](std::string id, std::vector<std::uint8_t> payload) {
    cms::bus::OutboxEntry e;
    e.id = std::move(id);
    e.stream_name = "CMS_DOMAIN_EVENTS";
    e.subject = "cms.domain.submission.graded";
    e.proto_type = "cms.v1.SubmissionGradedEvent";
    e.payload = std::move(payload);
    e.request_id = "req-batch";
    e.traceparent = trace->format_traceparent();
    return e;
  };
  cms::bus::OutboxStoreAdapter adapter{
      .claim_due =
          [&make_entry](std::int32_t /*batch*/) -> cms::Result<std::vector<cms::bus::OutboxEntry>> {
        return std::vector<cms::bus::OutboxEntry>{
            make_entry("id-fail", {1, 2}),
            make_entry("id-ok", {3, 4}),
        };
      },
      .mark_published =
          [&marked_ids](std::string_view id) -> cms::Result<void> {
        marked_ids.emplace_back(id);
        return {};
      },
      .record_failure =
          [&failed_ids](std::string_view id, std::int64_t /*backoff_ms*/,
                        std::string_view /*err*/) -> cms::Result<void> {
        failed_ids.emplace_back(id);
        return {};
      },
  };
  const auto batch_report = relay.relay_batch(adapter, 10);
  CHECK(batch_report.has_value());
  CHECK(batch_report->claimed == 2 && batch_report->published == 1 && batch_report->failed == 1);
  CHECK(marked_ids.size() == 1 && marked_ids[0] == "id-ok");
  CHECK(failed_ids.size() == 1 && failed_ids[0] == "id-fail");

  // DomainEventConsumer: ack success, nak transient, DLQ poison/exhausted.
  FakeConsumerTransport transport;
  FakePublisher dlq_pub;
  transport.queue = {
      cms::bus::NatsMessage{
          .subject = "cms.domain.auth.account_closed",
          .reply_subject = "$JS.ACK.CMS_DOMAIN_EVENTS.d.1.1.1.0.0",
          .headers = {{"Nats-Msg-Id", "m1"},
                      {"x-request-id", "r1"},
                      {"traceparent", trace->format_traceparent()},
                      {"x-cms-proto-type", "cms.v1.AccountClosedEvent"}},
          .payload = {10},
          .delivery_count = 1,
      },
      cms::bus::NatsMessage{
          .subject = "cms.domain.auth.account_closed",
          .reply_subject = "$JS.ACK.CMS_DOMAIN_EVENTS.d.1.2.1.0.0",
          .headers = {{"Nats-Msg-Id", "m2"},
                      {"x-request-id", "r2"},
                      {"traceparent", trace->format_traceparent()},
                      {"x-cms-proto-type", "cms.v1.AccountClosedEvent"}},
          .payload = {20},
          .delivery_count = 1,
      },
      cms::bus::NatsMessage{
          .subject = "cms.domain.auth.account_closed",
          .reply_subject = "$JS.ACK.CMS_DOMAIN_EVENTS.d.3.3.1.0.0",
          .headers = {{"Nats-Msg-Id", "m3"},
                      {"x-request-id", "r3"},
                      {"traceparent", trace->format_traceparent()},
                      {"x-cms-proto-type", "cms.v1.AccountClosedEvent"}},
          .payload = {30},
          .delivery_count = 3,
      },
  };
  cms::bus::PullConsumerOptions consumer_opts;
  consumer_opts.stream = "CMS_DOMAIN_EVENTS";
  consumer_opts.durable = "domain-event-test";
  consumer_opts.filter_subject = "cms.domain.>";
  consumer_opts.dlq_subject = "cms.dlq.domain.events";
  consumer_opts.max_deliver = 3;
  cms::bus::DomainEventConsumer consumer{
      transport, dlq_pub, consumer_opts,
      [](const cms::bus::NatsMessage& msg) -> cms::Result<void> {
        if (!msg.payload.empty() && msg.payload[0] == 10) {
          return {};
        }
        return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "transient"));
      }};
  const auto polled = consumer.poll_once();
  CHECK(polled.has_value() && *polled == 3);
  CHECK(transport.ensured == 1);
  CHECK(transport.acks == 2);
  CHECK(transport.naks == 1);
  CHECK(dlq_pub.subjects.size() == 1 && dlq_pub.subjects[0] == "cms.dlq.domain.events");

  if (!certs.ok || cms::bus::NatsJetStreamClient::backend_name() != "openssl-jetstream") {
    return;
  }

  // Loopback TLS NATS mock server verifying TLS upgrade, hostname verification, and PubAck.
  std::uint16_t port = 0;
  const int listen_fd = listen_loopback(port);
  CHECK(listen_fd >= 0);
  if (listen_fd < 0) {
    return;
  }
  std::atomic<bool> reject_publish{false};
  std::thread server_thread([listen_fd, &certs, &reject_publish]() {
    SSL_CTX* ctx = certs.make_server_ctx();
    if (ctx == nullptr) {
      ::close(listen_fd);
      return;
    }
    for (int conn_idx = 0; conn_idx < 2; ++conn_idx) {
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) {
        break;
      }
      const std::string info = "INFO {\"server_id\":\"mock\",\"tls_required\":true,\"headers\":true}\r\n";
      static_cast<void>(::send(cfd, info.data(), info.size(), MSG_NOSIGNAL));
      SSL* ssl = SSL_new(ctx);
      SSL_set_fd(ssl, cfd);
      if (SSL_accept(ssl) != 1) {
        SSL_free(ssl);
        ::close(cfd);
        continue;
      }
      std::string buf;
      std::array<char, 4096> chunk{};
      for (int iter = 0; iter < 16; ++iter) {
        const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
        if (n <= 0) {
          break;
        }
        buf.append(chunk.data(), static_cast<std::size_t>(n));
        while (true) {
          const auto crlf = buf.find("\r\n");
          if (crlf == std::string::npos) {
            break;
          }
          const std::string line = buf.substr(0, crlf);
          if (line.starts_with("PING")) {
            buf.erase(0, crlf + 2);
            const std::string pong = "PONG\r\n";
            static_cast<void>(SSL_write(ssl, pong.data(), static_cast<int>(pong.size())));
          } else if (line.starts_with("HPUB ")) {
            std::istringstream iss{line};
            std::string cmd;
            std::string subj;
            std::string reply;
            std::size_t hlen = 0;
            std::size_t tlen = 0;
            iss >> cmd >> subj >> reply >> hlen >> tlen;
            const std::size_t need = crlf + 2 + tlen + 2;
            if (buf.size() < need) {
              break;
            }
            buf.erase(0, need);
            const std::string ack_json =
                reject_publish.load()
                    ? R"({"error":{"code":503,"description":"discard new rejected"}})"
                    : R"({"stream":"CMS_DOMAIN_EVENTS","seq":7})";
            std::string msg = "MSG ";
            msg += reply;
            msg += " 1 ";
            msg += std::to_string(ack_json.size());
            msg += "\r\n";
            msg += ack_json;
            msg += "\r\n";
            static_cast<void>(SSL_write(ssl, msg.data(), static_cast<int>(msg.size())));
          } else {
            buf.erase(0, crlf + 2);
          }
        }
      }
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ::close(cfd);
    }
    SSL_CTX_free(ctx);
    ::close(listen_fd);
  });

  cms::bus::NatsClientConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = port;
  cfg.tls_enabled = true;
  cfg.require_tls = true;
  cfg.tls_ca_file = (certs.dir / "ca.crt").string();
  cfg.tls_server_name = "localhost";
  cfg.connect_timeout_ms = 2000;
  cfg.request_timeout_ms = 2000;
  cms::bus::NatsJetStreamClient client{cfg};
  const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = "msg-tls-1",
      .traceparent = trace->format_traceparent(),
      .request_id = "req-tls-1",
      .proto_type = "cms.v1.SubmissionGradedEvent",
  });
  CHECK(headers.has_value());
  const std::vector<std::uint8_t> payload{9, 8, 7};
  const auto pub_ok = client.publish_with_ack("cms.domain.submission.graded", *headers, payload);
  CHECK(pub_ok.has_value() && pub_ok->stream == "CMS_DOMAIN_EVENTS" && pub_ok->seq == 7);

  reject_publish.store(true);
  const auto pub_rej = client.publish_with_ack("cms.domain.submission.graded", *headers, payload);
  CHECK(!pub_rej.has_value());
  client.close();

  // Hostname mismatch must fail closed.
  auto bad_host_cfg = cfg;
  bad_host_cfg.tls_server_name = "wrong.internal";
  cms::bus::NatsJetStreamClient bad_client{bad_host_cfg};
  CHECK(!bad_client.publish_with_ack("cms.domain.submission.graded", *headers, payload).has_value());
  bad_client.close();

  server_thread.join();
}

void test_valkey_tls_and_ratelimit(const LoopbackCerts& certs) {
  if (!certs.ok) {
    return;
  }
  std::uint16_t port = 0;
  const int listen_fd = listen_loopback(port);
  CHECK(listen_fd >= 0);
  if (listen_fd < 0) {
    return;
  }
  setenv("CMS_TEST_VALKEY_PW", "test-acl-secret", 1);
  std::atomic<bool> saw_acl_auth{false};
  std::thread server_thread([listen_fd, &certs, &saw_acl_auth]() {
    SSL_CTX* ctx = certs.make_server_ctx();
    if (ctx == nullptr) {
      ::close(listen_fd);
      return;
    }
    int rl_count = 0;
    for (int conn_idx = 0; conn_idx < 2; ++conn_idx) {
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) {
        break;
      }
      SSL* ssl = SSL_new(ctx);
      SSL_set_fd(ssl, cfd);
      if (SSL_accept(ssl) != 1) {
        SSL_free(ssl);
        ::close(cfd);
        continue;
      }
      std::string buf;
      std::array<char, 4096> chunk{};
      auto read_line = [&]() -> std::optional<std::string> {
        while (true) {
          const auto pos = buf.find("\r\n");
          if (pos != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 2);
            return line;
          }
          const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
          if (n <= 0) {
            return std::nullopt;
          }
          buf.append(chunk.data(), static_cast<std::size_t>(n));
        }
      };
      while (auto head = read_line()) {
        if (head->empty() || (*head)[0] != '*') {
          break;
        }
        const int argc = std::stoi(head->substr(1));
        std::vector<std::string> args;
        for (int i = 0; i < argc; ++i) {
          auto len_line = read_line();
          if (!len_line || (*len_line)[0] != '$') {
            break;
          }
          const std::size_t len = static_cast<std::size_t>(std::stoi(len_line->substr(1)));
          while (buf.size() < len + 2) {
            const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
            if (n <= 0) {
              break;
            }
            buf.append(chunk.data(), static_cast<std::size_t>(n));
          }
          args.push_back(buf.substr(0, len));
          buf.erase(0, len + 2);
        }
        if (args.empty()) {
          break;
        }
        std::string resp = "+OK\r\n";
        if (args[0] == "AUTH") {
          if (args.size() == 3 && args[1] == "cms-auth" && args[2] == "test-acl-secret") {
            saw_acl_auth.store(true);
            resp = "+OK\r\n";
          } else {
            resp = "-WRONGPASS invalid\r\n";
          }
        } else if (args[0] == "PING") {
          resp = "+PONG\r\n";
        } else if (args[0] == "GET") {
          resp = "$5\r\nhello\r\n";
        } else if (args[0] == "DEL") {
          resp = ":1\r\n";
        } else if (args[0] == "EVAL") {
          rl_count += 1;
          if (rl_count <= 2) {
            resp = "*3\r\n:1\r\n:" + std::to_string(rl_count) + "\r\n:0\r\n";
          } else {
            resp = "*3\r\n:0\r\n:2\r\n:4500\r\n";
          }
        }
        static_cast<void>(SSL_write(ssl, resp.data(), static_cast<int>(resp.size())));
      }
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ::close(cfd);
    }
    SSL_CTX_free(ctx);
    ::close(listen_fd);
  });

  cms::cache::ValkeyConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = port;
  cfg.username = "cms-auth";
  cfg.password_env_name = "CMS_TEST_VALKEY_PW";
  cfg.default_ttl_seconds = 60;
  cfg.max_entries = 16;
  cfg.tls_enabled = true;
  cfg.tls_ca_file = (certs.dir / "ca.crt").string();
  cfg.tls_server_name = "localhost";
  CHECK(cms::cache::validate_valkey_config(cfg).has_value());

  cms::cache::ValkeyClient client{cfg};
  CHECK(client.ping().has_value());
  CHECK(saw_acl_auth.load());
  CHECK(client.set("cms:k", "hello", std::chrono::seconds{30}).has_value());
  const auto val = client.get("cms:k");
  CHECK(val.has_value() && val->has_value() && **val == "hello");
  const auto rl1 = client.check_rate_limit("cms:rl:login:1", 2, std::chrono::seconds{60}, 1000);
  CHECK(rl1.has_value() && rl1->allowed && rl1->current_count == 1 && rl1->retry_after_ms == 0);
  const auto rl2 = client.check_rate_limit("cms:rl:login:1", 2, std::chrono::seconds{60}, 2000);
  CHECK(rl2.has_value() && rl2->allowed && rl2->current_count == 2);
  const auto rl3 = client.check_rate_limit("cms:rl:login:1", 2, std::chrono::seconds{60}, 3000);
  CHECK(rl3.has_value() && !rl3->allowed && rl3->retry_after_ms == 4500);
  const auto del = client.del("cms:k");
  CHECK(del.has_value() && *del);
  client.close();

  auto bad_cfg = cfg;
  bad_cfg.tls_server_name = "wrong.internal";
  cms::cache::ValkeyClient bad_client{bad_cfg};
  CHECK(!bad_client.ping().has_value());
  bad_client.close();

  server_thread.join();
  unsetenv("CMS_TEST_VALKEY_PW");
}

void test_l1_valkey_facade(const LoopbackCerts& certs) {
  if (!certs.ok) {
    return;
  }
  std::uint16_t port = 0;
  const int listen_fd = listen_loopback(port);
  CHECK(listen_fd >= 0);
  if (listen_fd < 0) {
    return;
  }
  setenv("CMS_TEST_L1VK_PW", "test-acl-secret", 1);
  std::mutex store_mu;
  std::map<std::string, std::string> store;
  std::atomic<int> gets{0};
  std::atomic<bool> accepted{false};
  std::atomic<bool> saw_auth{false};
  std::thread server_thread([listen_fd, &certs, &store_mu, &store, &gets, &accepted, &saw_auth]() {
    SSL_CTX* ctx = certs.make_server_ctx();
    if (ctx == nullptr) {
      ::close(listen_fd);
      return;
    }
    const int cfd = ::accept(listen_fd, nullptr, nullptr);
    if (cfd >= 0) {
      accepted.store(true);
      SSL* ssl = SSL_new(ctx);
      SSL_set_fd(ssl, cfd);
      if (SSL_accept(ssl) == 1) {
        std::string buf;
        std::array<char, 4096> chunk{};
        auto read_line = [&]() -> std::optional<std::string> {
          while (true) {
            const auto pos = buf.find("\r\n");
            if (pos != std::string::npos) {
              std::string line = buf.substr(0, pos);
              buf.erase(0, pos + 2);
              return line;
            }
            const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
            if (n <= 0) {
              return std::nullopt;
            }
            buf.append(chunk.data(), static_cast<std::size_t>(n));
          }
        };
        auto bulk = [](const std::string& value) {
          return "$" + std::to_string(value.size()) + "\r\n" + value + "\r\n";
        };
        while (auto head = read_line()) {
          if (head->empty() || (*head)[0] != '*') {
            break;
          }
          const int argc = std::stoi(head->substr(1));
          std::vector<std::string> args;
          for (int i = 0; i < argc; ++i) {
            auto len_line = read_line();
            if (!len_line || (*len_line)[0] != '$') {
              break;
            }
            const std::size_t len = static_cast<std::size_t>(std::stoi(len_line->substr(1)));
            while (buf.size() < len + 2) {
              const int n = SSL_read(ssl, chunk.data(), static_cast<int>(chunk.size()));
              if (n <= 0) {
                break;
              }
              buf.append(chunk.data(), static_cast<std::size_t>(n));
            }
            args.push_back(buf.substr(0, len));
            buf.erase(0, len + 2);
          }
          if (args.empty()) {
            break;
          }
          std::string resp = "+OK\r\n";
          if (args[0] == "AUTH") {
            if (args.size() == 3 && args[1] == "cms-auth" && args[2] == "test-acl-secret") {
              saw_auth.store(true);
              resp = "+OK\r\n";
            } else {
              resp = "-WRONGPASS invalid\r\n";
            }
          } else if (args[0] == "PING") {
            resp = "+PONG\r\n";
          } else if (args[0] == "SET" && args.size() >= 3) {
            std::lock_guard<std::mutex> lock{store_mu};
            store[args[1]] = args[2];
            resp = "+OK\r\n";
          } else if (args[0] == "GET" && args.size() == 2) {
            gets.fetch_add(1);
            std::lock_guard<std::mutex> lock{store_mu};
            const auto it = store.find(args[1]);
            resp = it == store.end() ? "$-1\r\n" : bulk(it->second);
          } else if (args[0] == "DEL" && args.size() == 2) {
            std::lock_guard<std::mutex> lock{store_mu};
            const std::size_t removed = store.erase(args[1]);
            resp = ":" + std::to_string(removed) + "\r\n";
          } else if (args[0] == "SCAN" && args.size() >= 4) {
            std::vector<std::string> matches;
            {
              std::lock_guard<std::mutex> lock{store_mu};
              const std::string& pattern = args[3];
              const std::string prefix =
                  pattern.empty() ? std::string{} : pattern.substr(0, pattern.size() - 1);
              for (const auto& [key, value] : store) {
                if (key.starts_with(prefix)) {
                  matches.push_back(key);
                }
              }
            }
            resp = "*2\r\n" + bulk("0") + "*" + std::to_string(matches.size()) + "\r\n";
            for (const auto& key : matches) {
              resp += bulk(key);
            }
          } else {
            resp = "-ERR unsupported\r\n";
          }
          static_cast<void>(SSL_write(ssl, resp.data(), static_cast<int>(resp.size())));
        }
      }
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ::close(cfd);
    }
    SSL_CTX_free(ctx);
    ::close(listen_fd);
  });

  cms::cache::ValkeyConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = port;
  cfg.username = "cms-auth";
  cfg.password_env_name = "CMS_TEST_L1VK_PW";
  cfg.default_ttl_seconds = 60;
  cfg.max_entries = 8;
  cfg.tls_enabled = true;
  cfg.tls_ca_file = (certs.dir / "ca.crt").string();
  cfg.tls_server_name = "localhost";
  cms::cache::L1Valkey cache{cfg, 2};
  CHECK(cache.l1_capacity() == 2);
  CHECK(!accepted.load());

  CHECK(cache.put("bank.task", "a", "v1", std::chrono::seconds{60}).has_value());
  CHECK(saw_auth.load());
  auto stored = [&store_mu, &store](std::string_view key) -> std::optional<std::string> {
    std::lock_guard<std::mutex> lock{store_mu};
    const auto it = store.find(std::string{key});
    return it == store.end() ? std::nullopt : std::optional<std::string>{it->second};
  };
  CHECK(stored("cms:bank.task:a") == "v1");
  const auto l1_hit = cache.get("bank.task", "a");
  CHECK(l1_hit.has_value() && l1_hit->has_value() && **l1_hit == "v1");
  CHECK(gets.load() == 0);
  cache.flush_all();
  const auto reloaded = cache.get("bank.task", "a");
  CHECK(reloaded.has_value() && reloaded->has_value() && **reloaded == "v1");
  CHECK(gets.load() == 1);
  const auto l1_hit_again = cache.get("bank.task", "a");
  CHECK(l1_hit_again.has_value() && l1_hit_again->has_value() && **l1_hit_again == "v1");
  CHECK(gets.load() == 1);

  CHECK(cache.put("classroom.meta", "m", "v2", std::chrono::seconds{60}).has_value());
  const auto ns_removed = cache.invalidate_namespace("bank.task");
  CHECK(ns_removed.has_value() && *ns_removed >= 2);
  CHECK(!stored("cms:bank.task:a").has_value());
  CHECK(stored("cms:classroom.meta:m") == "v2");
  const auto class_hit = cache.get("classroom.meta", "m");
  CHECK(class_hit.has_value() && class_hit->has_value() && **class_hit == "v2");
  const auto miss = cache.get("bank.task", "a");
  CHECK(miss.has_value() && !miss->has_value());
  const auto invalidated = cache.invalidate("classroom.meta", "m");
  CHECK(invalidated.has_value() && *invalidated);
  CHECK(!stored("cms:classroom.meta:m").has_value());
  CHECK(cache.put("bad:ns", "k", "v", std::chrono::seconds{60}).has_value() == false);
  CHECK(cache.put("bank.task", "k", "v", std::chrono::seconds{0}).has_value() == false);
  CHECK(cache.ping().has_value());
  cache.close();
  server_thread.join();
  unsetenv("CMS_TEST_L1VK_PW");
}

void test_otlp_exporter() {
  // Drop-oldest queue semantics.
  auto make_span = [](std::string name) {
    cms::obs::SpanRecord rec;
    rec.name = std::move(name);
    return rec;
  };
  cms::obs::SpanQueue q{2};
  CHECK(q.push_drop_oldest(make_span("first")));
  CHECK(q.push_drop_oldest(make_span("second")));
  CHECK(!q.push_drop_oldest(make_span("third")));
  CHECK(q.dropped_count() == 1);
  const auto drained = q.drain(10);
  CHECK(drained.size() == 2 && drained[0].name == "second" && drained[1].name == "third");

  // RedMetrics bounded series cap.
  cms::obs::RedMetrics red{2};
  red.record("rpc.a", 10.0, false);
  red.record("rpc.a", 20.0, true);
  red.record("rpc.b", 5.0, false);
  red.record("rpc.c", 1.0, false);
  const auto snap = red.snapshot();
  CHECK(snap.size() == 2);
  CHECK(red.dropped_series_count() == 1);
  CHECK(snap[0].requests == 2 && snap[0].errors == 1 && snap[0].duration_sum_ms == 30.0);

  // Env loader.
  unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  const auto unset_cfg = cms::obs::OtlpExporterConfig::from_env("cms-test");
  CHECK(unset_cfg.has_value() && !unset_cfg->has_value());
  const auto unset_exporter = cms::obs::start_otlp_http_exporter_from_env("cms-test");
  CHECK(unset_exporter.has_value() && *unset_exporter == nullptr);
  setenv("OTEL_EXPORTER_OTLP_ENDPOINT", "ftp://bad:4318", 1);
  CHECK(!cms::obs::OtlpExporterConfig::from_env("cms-test").has_value());
  CHECK(!cms::obs::start_otlp_http_exporter_from_env("cms-test").has_value());

  // Protobuf payload encoding sanity.
  const auto trace = cms::obs::generate_trace_context(true);
  CHECK(trace.has_value());
  const std::vector<cms::obs::SpanRecord> spans{
      cms::obs::SpanRecord{
          .name = "handle_rpc",
          .trace_id = trace->trace_id,
          .span_id = trace->span_id,
          .parent_span_id = {},
          .start_unix_ns = 1000,
          .end_unix_ns = 2500,
          .ok = true,
      },
  };
  const auto trace_pb = cms::obs::encode_otlp_traces_protobuf("cms-test", spans);
  CHECK(!trace_pb.empty() && trace_pb.find("handle_rpc") != std::string::npos);
  CHECK(trace_pb.find("cms-test") != std::string::npos);
  const auto metric_pb = cms::obs::encode_otlp_metrics_protobuf("cms-test", snap, 1, 2500);
  CHECK(!metric_pb.empty() && metric_pb.find("cms_requests_total") != std::string::npos);
  CHECK(metric_pb.find("cms_otlp_dropped_spans_total") != std::string::npos);

  // Loopback HTTP OTLP collector.
  std::uint16_t port = 0;
  const int listen_fd = listen_loopback(port);
  CHECK(listen_fd >= 0);
  if (listen_fd < 0) {
    unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
    return;
  }
  std::atomic<int> trace_hits{0};
  std::atomic<int> metric_hits{0};
  std::atomic<bool> saw_protobuf_ct{false};
  std::thread http_thread([listen_fd, &trace_hits, &metric_hits, &saw_protobuf_ct]() {
    for (int i = 0; i < 2; ++i) {
      const int cfd = ::accept(listen_fd, nullptr, nullptr);
      if (cfd < 0) {
        break;
      }
      std::string req;
      std::array<char, 4096> chunk{};
      std::size_t content_length = 0;
      std::size_t header_end = std::string::npos;
      while (true) {
        const ssize_t n = ::recv(cfd, chunk.data(), chunk.size(), 0);
        if (n <= 0) {
          break;
        }
        req.append(chunk.data(), static_cast<std::size_t>(n));
        if (header_end == std::string::npos) {
          header_end = req.find("\r\n\r\n");
          if (header_end != std::string::npos) {
            const auto cl_pos = req.find("Content-Length:");
            if (cl_pos != std::string::npos && cl_pos < header_end) {
              content_length = static_cast<std::size_t>(std::stoul(req.substr(cl_pos + 15)));
            }
          }
        }
        if (header_end != std::string::npos && req.size() >= header_end + 4 + content_length) {
          break;
        }
      }
      if (req.find("POST /v1/traces ") == 0) {
        trace_hits.fetch_add(1);
      } else if (req.find("POST /v1/metrics ") == 0) {
        metric_hits.fetch_add(1);
      }
      if (req.find("application/x-protobuf") != std::string::npos) {
        saw_protobuf_ct.store(true);
      }
      const std::string reply = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      static_cast<void>(::send(cfd, reply.data(), reply.size(), MSG_NOSIGNAL));
      ::close(cfd);
    }
    ::close(listen_fd);
  });

  const std::string endpoint = "http://127.0.0.1:" + std::to_string(port) + "/";
  setenv("OTEL_EXPORTER_OTLP_ENDPOINT", endpoint.c_str(), 1);
  auto env_cfg = cms::obs::OtlpExporterConfig::from_env("cms-test");
  CHECK(env_cfg.has_value() && env_cfg->has_value());
  (**env_cfg).queue_capacity = 2;
  cms::obs::OtlpHttpExporter exporter{**env_cfg};
  CHECK(exporter.record_span(spans[0]));
  CHECK(exporter.record_span(spans[0]));
  CHECK(!exporter.record_span(spans[0]));
  exporter.record_request("GetTask", 12.5, false);
  const auto flushed = exporter.flush_once();
  CHECK(flushed.has_value());
  const auto stats = exporter.stats();
  CHECK(stats.exported_spans == 2 && stats.exported_batches == 2 && stats.dropped_spans == 1 &&
        stats.export_failures == 0);
  http_thread.join();
  CHECK(trace_hits.load() == 1 && metric_hits.load() == 1 && saw_protobuf_ct.load());
  auto started_exporter = cms::obs::start_otlp_http_exporter_from_env("cms-test");
  CHECK(started_exporter.has_value() && *started_exporter != nullptr);
  if (started_exporter && *started_exporter) {
    cms::obs::stop_otlp_http_exporter(*started_exporter);
  }
  unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
}

}  // namespace

auto main(int argc, char** argv) -> int {
  const char* argv0 = argc > 0 ? argv[0] : nullptr;
  test_envelope_sealer();
  test_paseto_v4_public();
  test_authz_policy();
  test_observability();
  test_mtls_metadata();
  test_nats_bus(argv0);
  test_l1_cache();
  test_garage_keys();
  LoopbackCerts certs;
  CHECK(certs.generate("tls"));
  test_nats_tls_and_consumers(certs);
  test_valkey_tls_and_ratelimit(certs);
  test_l1_valkey_facade(certs);
  test_otlp_exporter();

  if (g_failures > 0) {
    std::cerr << "FAILED: " << g_failures << " assertion(s) failed\n";
    return 1;
  }
  std::cout << "PASS: all Wave 1 core tests passed\n";
  return 0;
}
