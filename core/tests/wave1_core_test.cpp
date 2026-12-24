#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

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
  logger->info("{fake\ninjected");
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
    CHECK(manifest->streams.size() == 7);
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

  if (g_failures > 0) {
    std::cerr << "FAILED: " << g_failures << " assertion(s) failed\n";
    return 1;
  }
  std::cout << "PASS: all Wave 1 core tests passed\n";
  return 0;
}
