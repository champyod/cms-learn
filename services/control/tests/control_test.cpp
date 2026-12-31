#include <cms/control/audit_ledger.hpp>
#include <cms/control/config_store.hpp>
#include <cms/control/secret_store.hpp>
#include <cms/control/uds_server.hpp>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sodium.h>

#include <cms/authz/policy.hpp>
#include <cms/crypto/envelope.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/obs/observability.hpp>
#include <cms/store/garage_keys.hpp>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

[[nodiscard]] auto make_key_bytes(std::uint8_t fill) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> key{};
  key.fill(fill);
  return key;
}

[[nodiscard]] auto make_peer_unix_actor(std::string_view id) -> cms::authz::ActorContext {
  cms::authz::ActorContext actor;
  actor.principal_id = std::string{id};
  actor.kind = cms::authz::ActorKind::peer_unix;
  actor.effective_caps.grant(cms::authz::Capability::settings_read);
  actor.effective_caps.grant(cms::authz::Capability::settings_write);
  actor.effective_caps.grant(cms::authz::Capability::settings_secret_write);
  actor.effective_caps.grant(cms::authz::Capability::audit_read);
  actor.service_name = "cmsctl";
  return actor;
}

[[nodiscard]] auto uds_round_trip(const std::string& socket_path, std::string_view request_json)
    -> std::string {
  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  expect(fd >= 0, "client socket created");
  if (fd < 0) {
    return "";
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path.data(), socket_path.size());
  const int rc = connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  expect(rc == 0, "client connected to UDS server");
  if (rc != 0) {
    close(fd);
    return "";
  }
  const auto sent = cms::control::write_uds_frame(fd, request_json);
  expect(sent.has_value(), "client wrote UDS request frame");
  const auto reply = cms::control::read_uds_frame(fd);
  close(fd);
  expect(reply.has_value(), "client read UDS reply frame");
  return reply.has_value() ? *reply : "";
}

[[nodiscard]] auto hex_to_bytes_32(std::string_view hex) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> out{};
  if (hex.size() != 64) {
    return out;
  }
  auto nib = [](char ch) -> std::uint8_t {
    if (ch >= '0' && ch <= '9') {
      return static_cast<std::uint8_t>(ch - '0');
    }
    return static_cast<std::uint8_t>(10 + (ch - 'a'));
  };
  for (std::size_t i = 0; i < 32; ++i) {
    const unsigned int hi = nib(hex[i * 2]);
    const unsigned int lo = nib(hex[(i * 2) + 1]);
    out[i] = static_cast<std::uint8_t>((hi << 4U) | lo);
  }
  return out;
}

[[nodiscard]] auto base64_decode(std::string_view encoded) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out(encoded.size());
  std::size_t bin_len = 0;
  if (sodium_base642bin(out.data(), out.size(), encoded.data(), encoded.size(), nullptr, &bin_len,
                        nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
    return {};
  }
  out.resize(bin_len);
  return out;
}

struct DecodedCacheInvalidate {
  std::string cache_namespace;
  std::vector<std::string> keys;
};

[[nodiscard]] auto decode_cache_invalidate_bytes(std::span<const std::uint8_t> bytes)
    -> DecodedCacheInvalidate {
  DecodedCacheInvalidate out;
  std::size_t pos = 0;
  while (pos < bytes.size()) {
    const auto tag = bytes[pos++];
    std::uint64_t length = 0;
    unsigned shift = 0;
    while (pos < bytes.size() && shift <= 63U) {
      const auto byte = bytes[pos++];
      length |= (static_cast<std::uint64_t>(byte & 0x7FU)) << shift;
      if ((byte & 0x80U) == 0U) {
        break;
      }
      shift += 7U;
    }
    if (length > bytes.size() - pos) {
      return out;
    }
    std::string text{reinterpret_cast<const char*>(bytes.data() + pos),
                     static_cast<std::size_t>(length)};
    pos += static_cast<std::size_t>(length);
    if (tag == 0x0AU) {
      out.cache_namespace = std::move(text);
    } else if (tag == 0x12U) {
      out.keys.push_back(std::move(text));
    }
  }
  return out;
}

void run_unit_tests() {
  const auto valid_a = cms::control::validate_config_snapshot(
      R"({"site.default_locale":"en","api.rate_limit_rpm":120,"api.maintenance_mode":false})");
  const auto valid_b = cms::control::validate_config_snapshot(
      R"({"api.maintenance_mode": false, "api.rate_limit_rpm": 120, "site.default_locale": "en"})");
  expect(valid_a.has_value() && valid_b.has_value(), "valid config snapshots accepted");
  if (valid_a.has_value() && valid_b.has_value()) {
    expect(valid_a->canonical_json == valid_b->canonical_json, "canonical JSON ignores key order");
    expect(valid_a->digest_sha256 == valid_b->digest_sha256, "canonical SHA-256 digest matches");
    expect(cms::store::is_valid_sha256_hex(valid_a->digest_sha256), "digest is 64 lowercase hex");
  }

  if (valid_a.has_value()) {
    const auto expanded = cms::control::expand_snapshot_settings(valid_a->canonical_json);
    expect(expanded.has_value() && expanded->size() == 3,
           "snapshot expands to one SettingValue per stored key");
    if (expanded.has_value() && expanded->size() == 3) {
      expect((*expanded)[0].key == "api.maintenance_mode" &&
                 (*expanded)[0].value_json == "false" &&
                 (*expanded)[0].tier == cms::control::SettingTier::operator_tier &&
                 (*expanded)[0].hot_reloadable,
             "boolean setting expansion keeps canonical value and registry tier");
      expect((*expanded)[1].key == "api.rate_limit_rpm" &&
                 (*expanded)[1].value_json == "120" &&
                 (*expanded)[1].tier == cms::control::SettingTier::runtime,
             "integer setting expansion keeps canonical value");
      expect((*expanded)[2].key == "site.default_locale" &&
                 (*expanded)[2].value_json == "\"en\"" &&
                 (*expanded)[2].hot_reloadable,
             "text setting expansion emits JSON-quoted value");
    }
  }
  const auto bad_expansion = cms::control::expand_snapshot_settings(R"({"unknown.setting":true})");
  expect(!bad_expansion.has_value(), "stored snapshot with unknown key fails expansion");

  const auto unknown_key = cms::control::validate_config_snapshot(R"({"unknown.setting":true})");
  expect(!unknown_key.has_value() && unknown_key.error().code == cms::ErrorCode::invalid_argument,
         "unknown config key rejected");

  const auto bad_range = cms::control::validate_config_snapshot(R"({"api.rate_limit_rpm":5})");
  expect(!bad_range.has_value() && bad_range.error().code == cms::ErrorCode::invalid_argument,
         "out-of-range integer rejected");

  const auto bad_type = cms::control::validate_config_snapshot(R"({"api.rate_limit_rpm":"120"})");
  expect(!bad_type.has_value() && bad_type.error().code == cms::ErrorCode::invalid_argument,
         "wrong setting type rejected");

  const auto bad_enum = cms::control::validate_config_snapshot(R"({"site.default_locale":"fr"})");
  expect(!bad_enum.has_value() && bad_enum.error().code == cms::ErrorCode::invalid_argument,
         "disallowed enum string rejected");

  const auto forbidden_secret =
      cms::control::validate_config_snapshot(R"({"db.password":"hunter2"})");
  expect(!forbidden_secret.has_value() &&
             forbidden_secret.error().message.find("secret") != std::string::npos,
         "forbidden secret key rejected in plain snapshot");

  const auto dup_keys = cms::control::validate_config_snapshot(
      R"({"api.rate_limit_rpm":100,"api.rate_limit_rpm":200})");
  expect(!dup_keys.has_value(), "duplicate JSON keys rejected");

  const auto trailing =
      cms::control::validate_config_snapshot(R"({"api.maintenance_mode":true} garbage)");
  expect(!trailing.has_value(), "trailing JSON garbage rejected");

  const auto diffs = cms::control::compute_config_diff(
      R"({"api.maintenance_mode":false,"api.rate_limit_rpm":100,"site.display_name":"Old"})",
      R"({"api.maintenance_mode":false,"api.rate_limit_rpm":250,"judge.worker_concurrency":4})");
  expect(diffs.has_value(), "config diff succeeded");
  if (diffs.has_value()) {
    expect(diffs->size() == 3, "diff reports added, changed, and removed");
    expect((*diffs)[0].key == "api.rate_limit_rpm" && (*diffs)[0].kind == "changed" &&
               !(*diffs)[0].requires_restart,
           "rate limit diff classified as changed hot-reloadable");
    expect((*diffs)[1].key == "judge.worker_concurrency" && (*diffs)[1].kind == "added" &&
               (*diffs)[1].requires_restart,
           "worker concurrency diff classified as added requiring restart");
    expect((*diffs)[2].key == "site.display_name" && (*diffs)[2].kind == "removed",
           "display name diff classified as removed");
    const std::string diff_json = cms::control::serialize_config_diff_json(*diffs);
    const std::string digest_1 = cms::control::compute_plan_digest(1, valid_a->canonical_json, diff_json);
    const std::string digest_2 = cms::control::compute_plan_digest(2, valid_a->canonical_json, diff_json);
    expect(digest_1 != digest_2, "plan digest binds base_version");
  }

  const auto event_bytes = cms::control::encode_control_snapshot_event(
      3, valid_a->digest_sha256, {"api.rate_limit_rpm"}, true);
  expect(!event_bytes.empty(), "ControlSnapshotEvent encodes non-empty protobuf bytes");
  const auto empty_invalidate =
      cms::control::encode_cache_invalidate_event("bank", {});
  const std::vector<std::uint8_t> empty_invalidate_bytes(
      reinterpret_cast<const std::uint8_t*>(empty_invalidate.data()),
      reinterpret_cast<const std::uint8_t*>(empty_invalidate.data()) + empty_invalidate.size());
  const auto decoded_empty = decode_cache_invalidate_bytes(empty_invalidate_bytes);
  expect(decoded_empty.cache_namespace == "bank" && decoded_empty.keys.empty(),
         "CacheInvalidateEvent encodes namespace with zero keys for namespace flush");
  const std::array<std::string, 2> keyed_keys{"slug-1", "slug-2"};
  const auto keyed_invalidate =
      cms::control::encode_cache_invalidate_event("bank.task", keyed_keys);
  const std::vector<std::uint8_t> keyed_bytes(
      reinterpret_cast<const std::uint8_t*>(keyed_invalidate.data()),
      reinterpret_cast<const std::uint8_t*>(keyed_invalidate.data()) + keyed_invalidate.size());
  const auto decoded_keyed = decode_cache_invalidate_bytes(keyed_bytes);
  expect(decoded_keyed.cache_namespace == "bank.task" &&
             decoded_keyed.keys == std::vector<std::string>({"slug-1", "slug-2"}),
         "CacheInvalidateEvent encodes namespace and explicit keys");

  expect(cms::control::validate_secret_key("db.app_key-1").has_value(), "valid secret key accepted");
  expect(!cms::control::validate_secret_key("").has_value(), "empty secret key rejected");
  expect(!cms::control::validate_secret_key("bad|key").has_value(), "pipe in secret key rejected");
  expect(!cms::control::validate_secret_key("BadKey").has_value(), "uppercase secret key rejected");
  expect(!cms::control::validate_secret_key(std::string(129, 'a')).has_value(),
         "oversized secret key rejected");

  const auto redacted = cms::control::redact_and_canonicalize_audit_metadata(
      R"({"z_note":"ok","path":"/v1/tasks","pattern":"abc","password":"leak","totp_seed":"123","pat":"cmsl_pat_secret","user_jwt":"j1","nested":{"api_key":"k1","safe":42},"email":"a@b.c","source_code":"int main(){}"})");
  expect(redacted.has_value(), "audit metadata redaction succeeded");
  if (redacted.has_value()) {
    expect(redacted->find("leak") == std::string::npos, "password redacted");
    expect(redacted->find("123") == std::string::npos, "totp_seed redacted");
    expect(redacted->find("cmsl_pat_secret") == std::string::npos, "pat redacted");
    expect(redacted->find("j1") == std::string::npos, "user_jwt redacted");
    expect(redacted->find("k1") == std::string::npos, "nested api_key redacted");
    expect(redacted->find("a@b.c") == std::string::npos, "email redacted");
    expect(redacted->find("int main") == std::string::npos, "source_code redacted");
    expect(redacted->find("/v1/tasks") != std::string::npos, "path not over-redacted");
    expect(redacted->find("abc") != std::string::npos, "pattern not over-redacted");
    expect(redacted->find("[REDACTED]") != std::string::npos, "redacted marker present");
  }

  const auto nul_escape =
      cms::control::redact_and_canonicalize_audit_metadata(R"({"bad":"\u0000"})");
  expect(!nul_escape.has_value(), "NUL unicode escape rejected in JSON");

  const auto float_norm =
      cms::control::redact_and_canonicalize_audit_metadata(R"({"neg_zero":-0.0,"big":1e20})");
  expect(float_norm.has_value() && *float_norm == R"({"big":100000000000000000000,"neg_zero":0})",
         "canonical JSON normalizes -0.0 and 1e20 matching PostgreSQL jsonb");

  const std::array<std::uint8_t, 32> genesis{};
  const cms::control::AuditEntryFields f1{
      .source_service = "cmsctl",
      .actor_kind = "peer_unix",
      .actor_id = "unix:0:root",
      .action = "config.apply",
      .target_kind = "config_version",
      .target_id = "2",
      .outcome = "succeeded",
      .canonical_metadata_json = R"({"plan":"p1"})",
      .request_id = "req-1",
  };
  auto f2 = f1;
  f2.target_id = "3";
  const auto h1 = cms::control::compute_audit_entry_hash(genesis, f1);
  const auto h1_repeat = cms::control::compute_audit_entry_hash(genesis, f1);
  const auto h2 = cms::control::compute_audit_entry_hash(h1, f2);
  expect(h1 == h1_repeat, "audit entry hash is deterministic");
  expect(h1 != h2, "audit entry hash changes with prev_hash and fields");

  const auto peer_actor = make_peer_unix_actor("unix:1000:ops");
  const auto peer_src = cms::control::resolve_audit_source_service(peer_actor, "", "");
  expect(peer_src.has_value() && *peer_src == "cmsctl", "peer_unix binds to cmsctl");
  expect(!cms::control::resolve_audit_source_service(peer_actor, "", "spoofed").has_value(),
         "peer_unix rejects mismatched claimed source_service");

  cms::authz::ActorContext svc_actor;
  svc_actor.kind = cms::authz::ActorKind::service;
  svc_actor.principal_id = "svc:api";
  expect(!cms::control::resolve_audit_source_service(svc_actor, "", "api").has_value(),
         "non-peer_unix rejects missing mTLS peer SAN");
  expect(!cms::control::resolve_audit_source_service(svc_actor, "spiffe://cms/api", "spiffe://cms/auth")
              .has_value(),
         "non-peer_unix rejects mismatched mTLS peer SAN");
  const auto svc_src =
      cms::control::resolve_audit_source_service(svc_actor, "spiffe://cms/api", "spiffe://cms/api");
  expect(svc_src.has_value() && *svc_src == "spiffe://cms/api", "matching mTLS peer SAN accepted");

  const auto kp = cms::crypto::Ed25519Keypair::generate();
  const auto other_kp = cms::crypto::Ed25519Keypair::generate();
  expect(kp.has_value() && other_kp.has_value(), "Ed25519 keypairs generated");
  if (kp.has_value() && other_kp.has_value()) {
    const std::string msg = cms::control::format_checkpoint_message(1, 3, h2);
    std::array<std::uint8_t, 64> sig{};
    crypto_sign_detached(sig.data(), nullptr, reinterpret_cast<const unsigned char*>(msg.data()),
                         msg.size(), kp->secret_key().data());
    expect(cms::control::verify_checkpoint_signature(kp->public_key(), 1, 3, h2, sig),
           "valid Ed25519 checkpoint signature verified");
    expect(!cms::control::verify_checkpoint_signature(kp->public_key(), 1, 4, h2, sig),
           "tampered to_seq rejected");
    expect(!cms::control::verify_checkpoint_signature(kp->public_key(), 1, 3, h1, sig),
           "tampered tip_hash rejected");
    expect(!cms::control::verify_checkpoint_signature(other_kp->public_key(), 1, 3, h2, sig),
           "wrong public key rejected");
    auto bad_sig = sig;
    bad_sig[0] ^= 0x01U;
    expect(!cms::control::verify_checkpoint_signature(kp->public_key(), 1, 3, h2, bad_sig),
           "flipped signature byte rejected");
  }

  expect(!cms::control::validate_uds_frame_length(0).has_value(), "zero-length UDS frame rejected");
  expect(!cms::control::validate_uds_frame_length(
              static_cast<std::uint32_t>(cms::control::MAX_UDS_FRAME_BYTES + 1))
              .has_value(),
         "oversized UDS frame rejected");
  expect(cms::control::validate_uds_frame_length(
             static_cast<std::uint32_t>(cms::control::MAX_UDS_FRAME_BYTES))
             .has_value(),
         "max-size UDS frame length accepted");

  expect(!cms::control::is_peer_uid_gid_allowed(0, 0, {}, {}),
         "empty UDS allowlist fails closed");
  expect(cms::control::is_peer_uid_gid_allowed(1000, 2000, {1000}, {}),
         "allowlisted UID admitted");
  expect(cms::control::is_peer_uid_gid_allowed(1001, 2000, {}, {2000}),
         "allowlisted GID admitted");
  expect(!cms::control::is_peer_uid_gid_allowed(1001, 2001, {1000}, {2000}),
         "unlisted UID/GID denied");

  int fds[2]{-1, -1};
  expect(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair created");
  if (fds[0] >= 0 && fds[1] >= 0) {
    const auto wr = cms::control::write_uds_frame(fds[0], R"({"method":"WhoAmI"})");
    const auto rd = cms::control::read_uds_frame(fds[1]);
    expect(wr.has_value() && rd.has_value() && *rd == R"({"method":"WhoAmI"})",
           "UDS frame round-trip over socketpair");
    close(fds[0]);
    close(fds[1]);
  }
}

void run_live_tests(std::string_view app_dsn, std::string_view audit_dsn) {
  cms::db::PoolConfig app_cfg;
  app_cfg.dsn = std::string{app_dsn};
  app_cfg.min_connections = 1;
  app_cfg.max_connections = 4;
  app_cfg.acquire_timeout_ms = 3000;
  app_cfg.statement_timeout_ms = 5000;
  app_cfg.application_name = "cms_control_test_app";

  cms::db::PoolConfig audit_cfg = app_cfg;
  audit_cfg.dsn = std::string{audit_dsn};
  audit_cfg.application_name = "cms_control_test_audit";

  auto app_pool = cms::db::PgPool::create(app_cfg);
  auto audit_pool = cms::db::PgPool::create(audit_cfg);
  expect(app_pool.has_value(), "connected cms_control_app pool");
  expect(audit_pool.has_value(), "connected cms_control_audit_writer pool");
  if (!app_pool.has_value() || !audit_pool.has_value()) {
    return;
  }

  const auto actor = make_peer_unix_actor("unix:0:control-test");
  cms::authz::ActorContext unprivileged_admin;
  unprivileged_admin.principal_id = "admin-no-step-up";
  unprivileged_admin.kind = cms::authz::ActorKind::admin;
  unprivileged_admin.effective_caps.grant(cms::authz::Capability::settings_write);
  unprivileged_admin.effective_caps.grant(cms::authz::Capability::settings_secret_write);
  unprivileged_admin.step_up_elevated = false;

  cms::control::ConfigStore config_store{*app_pool};
  const auto init = config_store.ensure_initial_version(
      actor, R"({"api.maintenance_mode":false,"api.rate_limit_rpm":100,"site.default_locale":"en"})",
      "initial bootstrap");
  expect(init.has_value() && init->version == 1, "config version 1 bootstrapped");

  const auto denied_plan = config_store.plan_config(
      unprivileged_admin, R"({"api.maintenance_mode":true})", "should fail");
  expect(!denied_plan.has_value() && denied_plan.error().code == cms::ErrorCode::permission_denied,
         "admin without step_up_elevated denied PlanConfig");

  const auto plan1 = config_store.plan_config(
      actor, R"({"api.maintenance_mode":false,"api.rate_limit_rpm":200,"site.default_locale":"th"})",
      "raise rate limit and locale",
      cms::control::ConfigCallContext{.caller_service = "cmsctl",
                                      .idempotency_key = "plan-idem-1",
                                      .request_id = "req-plan-1",
                                      .traceparent = ""});
  const auto plan1_replay = config_store.plan_config(
      actor, R"({"api.maintenance_mode":false,"api.rate_limit_rpm":200,"site.default_locale":"th"})",
      "raise rate limit and locale",
      cms::control::ConfigCallContext{.caller_service = "cmsctl",
                                      .idempotency_key = "plan-idem-1",
                                      .request_id = "req-plan-1",
                                      .traceparent = ""});
  expect(plan1.has_value() && plan1_replay.has_value(), "plan and replay succeeded");
  expect(plan1.has_value() && plan1_replay.has_value() && plan1->plan_id == plan1_replay->plan_id &&
             plan1_replay->diffs.size() == 2,
         "plan idempotency returns same plan_id with populated diffs");

  const auto plan_stale = config_store.plan_config(
      actor, R"({"api.maintenance_mode":true,"api.rate_limit_rpm":100,"site.default_locale":"en"})",
      "competing plan on v1");
  expect(plan_stale.has_value(), "competing plan created on v1");

  if (plan1.has_value() && plan_stale.has_value()) {
    const auto empty_digest = config_store.apply_config(actor, plan1->plan_id, "");
    expect(!empty_digest.has_value() &&
               empty_digest.error().code == cms::ErrorCode::invalid_argument,
           "empty expected_plan_digest_sha256 rejected");

    const auto applied = config_store.apply_config(
        actor, plan1->plan_id, plan1->plan_digest_sha256,
        cms::control::ConfigCallContext{.caller_service = "cmsctl",
                                        .idempotency_key = "apply-idem-1",
                                        .request_id = "req-apply-1",
                                        .traceparent = ""});
    expect(applied.has_value() && applied->active_version == 2 && !applied->replayed,
           "plan1 applied as version 2");

    const auto applied_replay = config_store.apply_config(
        actor, plan1->plan_id, plan1->plan_digest_sha256,
        cms::control::ConfigCallContext{.caller_service = "cmsctl",
                                        .idempotency_key = "apply-idem-1",
                                        .request_id = "req-apply-1",
                                        .traceparent = ""});
    expect(applied_replay.has_value() && applied_replay->active_version == 2 &&
               applied_replay->replayed,
           "apply idempotency replays version 2");

    const auto stale_apply =
        config_store.apply_config(actor, plan_stale->plan_id, plan_stale->plan_digest_sha256);
    expect(!stale_apply.has_value() && stale_apply.error().code == cms::ErrorCode::conflict,
           "stale base_version plan rejected with conflict");

    const auto ver_diff = config_store.diff_versions(1, 2);
    expect(ver_diff.has_value() && ver_diff->size() == 2, "diff_versions(1,2) returns 2 changes");
  }

  const auto self_rollback = config_store.rollback_config(actor, 2, "noop rollback");
  expect(!self_rollback.has_value() &&
             self_rollback.error().code == cms::ErrorCode::invalid_argument,
         "rollback targeting active_version rejected");

  const auto rolled = config_store.rollback_config(
      actor, 1, "rollback to v1",
      cms::control::ConfigCallContext{.caller_service = "cmsctl",
                                      .idempotency_key = "rollback-idem-1",
                                      .request_id = "req-rb-1",
                                      .traceparent = ""});
  expect(rolled.has_value() && rolled->active_version == 3 &&
             rolled->rolled_back_from_version == 2,
         "rollback creates v3 pointing rolled_back_from_version=2");

  {
    auto conn = (*app_pool)->acquire();
    expect(conn.has_value(), "acquired conn to inspect outbox");
    if (conn.has_value()) {
      auto outbox = conn->exec_params(
          "SELECT count(*)::text FROM outbox_events"
          " WHERE subject = 'cms.control.snapshot.updated'"
          "   AND payload_proto_type = 'cms.v1.ControlSnapshotEvent'",
          {});
      expect(outbox.has_value() && outbox->row_count() == 1 && outbox->text(0, 0) == "2",
             "apply and rollback each enqueued one ControlSnapshotEvent outbox row");
      auto invalidations = conn->exec_params(
          "SELECT aggregate_id, request_id, payload_bytes FROM outbox_events"
          " WHERE subject = 'cms.control.cache.invalidate'"
          "   AND payload_proto_type = 'cms.v1.CacheInvalidateEvent'",
          {});
      std::map<std::string, std::string> namespaces_by_request;
      bool empty_keys = true;
      if (invalidations.has_value()) {
        for (int row = 0; row < invalidations->row_count(); ++row) {
          const auto payload = invalidations->bytea(row, 2);
          if (!payload.has_value()) {
            empty_keys = false;
            continue;
          }
          const std::vector<std::uint8_t> bytes(
              reinterpret_cast<const std::uint8_t*>(payload->data()),
              reinterpret_cast<const std::uint8_t*>(payload->data()) + payload->size());
          const auto decoded = decode_cache_invalidate_bytes(bytes);
          namespaces_by_request[std::string{invalidations->text(row, 1)} + ":" +
                                decoded.cache_namespace] =
              std::string{invalidations->text(row, 0)};
          empty_keys = empty_keys && decoded.keys.empty();
        }
      }
      expect(invalidations.has_value() && invalidations->row_count() == 4 && empty_keys &&
                 namespaces_by_request.contains("req-apply-1:bank") &&
                 namespaces_by_request.contains("req-apply-1:bank.task") &&
                 namespaces_by_request.contains("req-rb-1:bank") &&
                 namespaces_by_request.contains("req-rb-1:bank.task") &&
                 namespaces_by_request["req-apply-1:bank"] == "2" &&
                 namespaces_by_request["req-rb-1:bank"] == "3",
             "apply and rollback enqueue bank and bank.task CacheInvalidateEvent outbox rows");
    }
  }

  auto mk1 = cms::crypto::MasterKey::from_bytes("mk-v1", make_key_bytes(0x11));
  auto mk2 = cms::crypto::MasterKey::from_bytes("mk-v2", make_key_bytes(0x22));
  auto mk1_copy = cms::crypto::MasterKey::from_bytes("mk-v1", make_key_bytes(0x11));
  auto mk2_only = cms::crypto::MasterKey::from_bytes("mk-v2", make_key_bytes(0x22));
  expect(mk1.has_value() && mk2.has_value() && mk1_copy.has_value() && mk2_only.has_value(),
         "master keys constructed");
  if (mk1.has_value() && mk2.has_value() && mk1_copy.has_value() && mk2_only.has_value()) {
    auto ring1 = cms::crypto::MasterKeyRing::create(*mk1);
    auto ring2_dual = cms::crypto::MasterKeyRing::create(*mk2, *mk1_copy);
    expect(ring1.has_value() && ring2_dual.has_value(), "master key rings created");
    if (ring1.has_value() && ring2_dual.has_value()) {
      cms::control::SecretStore secret_store{*app_pool, *ring1};
      const std::string secret_val_a = "super-secret-value-alpha-998877";
      const auto put_denied =
          secret_store.put_secret(unprivileged_admin, "jwt.signing", secret_val_a, "nope");
      expect(!put_denied.has_value() &&
                 put_denied.error().code == cms::ErrorCode::permission_denied,
             "admin without step_up_elevated denied put_secret");

      const auto s1 = secret_store.put_secret(actor, "jwt.signing", "initial-val", "initial");
      const auto s1_v2 = secret_store.put_secret(actor, "jwt.signing", secret_val_a, "update");
      const auto s2 = secret_store.put_secret(actor, "smtp.pass", "smtp-secret-beta", "smtp");
      expect(s1.has_value() && s1->key_version == 1 && s1->master_key_id == "mk-v1",
             "secret v1 sealed under mk-v1");
      expect(s1_v2.has_value() && s1_v2->key_version == 2, "secret update incremented key_version");
      expect(s2.has_value() && s2->key_version == 1, "second secret sealed");
      const cms::control::MutationCallContext put_ctx{
          .caller_service = "cmsctl",
          .idempotency_key = "put-idem-1",
          .request_id = "req-put-1",
          .traceparent = "",
      };
      const auto s3 = secret_store.put_secret(actor, "smtp.pass", "smtp-secret-gamma", "third",
                                              put_ctx);
      const auto s3_replay = secret_store.put_secret(actor, "smtp.pass", "smtp-secret-gamma",
                                                     "third", put_ctx);
      expect(s3.has_value() && s3_replay.has_value() &&
                 s3_replay->key_version == s3->key_version &&
                 s3_replay->master_key_id == s3->master_key_id &&
                 s3->key_version == 2,
             "put_secret idempotency replays the same version without resealing");

      const auto get_denied = secret_store.get_secret(unprivileged_admin, "jwt.signing");
      expect(!get_denied.has_value() &&
                 get_denied.error().code == cms::ErrorCode::permission_denied,
             "admin without step_up_elevated denied get_secret");

      const auto opened_before = secret_store.get_secret(actor, "jwt.signing");
      expect(opened_before.has_value() && *opened_before == secret_val_a,
             "secret decrypted before rotation");

      const cms::control::MutationCallContext rotate_ctx{
          .caller_service = "cmsctl",
          .idempotency_key = "rotate-idem-1",
          .request_id = "req-rot-1",
          .traceparent = "",
      };
      const auto rotated =
          secret_store.rotate_seal_key(actor, *ring2_dual, "scheduled rotation", rotate_ctx);
      expect(rotated.has_value() && rotated->active_master_key_id == "mk-v2" &&
                 rotated->rewrapped_secret_count == 2,
             "rotate_seal_key rewrapped both secrets under mk-v2");
      const auto rotated_replay =
          secret_store.rotate_seal_key(actor, *ring2_dual, "scheduled rotation", rotate_ctx);
      expect(rotated_replay.has_value() &&
                 rotated_replay->active_master_key_id == "mk-v2" &&
                 rotated_replay->rewrapped_secret_count == 2,
             "rotate_seal_key idempotency replays the same rotation result");

      const auto opened_after = secret_store.get_secret(actor, "jwt.signing");
      const auto opened_smtp = secret_store.get_secret(actor, "smtp.pass");
      expect(opened_after.has_value() && *opened_after == secret_val_a,
             "secret decrypted after rotation");
      expect(opened_smtp.has_value() && *opened_smtp == "smtp-secret-gamma",
             "second secret decrypted after rotation");

      auto meta = secret_store.get_secret_metadata("jwt.signing");
      expect(meta.has_value() && meta->master_key_id == "mk-v2" && meta->key_version == 2,
             "rotated secret keeps key_version and updates master_key_id");

      auto ring2_only = cms::crypto::MasterKeyRing::create(*mk2_only);
      expect(ring2_only.has_value(), "single mk-v2 ring created");
      if (ring2_only.has_value()) {
        cms::control::SecretStore post_retire_store{*app_pool, *ring2_only};
        const auto opened_no_prev = post_retire_store.get_secret(actor, "jwt.signing");
        expect(opened_no_prev.has_value() && *opened_no_prev == secret_val_a,
               "secret opens with mk-v2 alone after mk-v1 retired");
      }

      auto bad_ring = cms::crypto::MasterKeyRing::create(*mk1_copy);
      if (bad_ring.has_value()) {
        cms::control::SecretStore wrong_key_store{*app_pool, *bad_ring};
        const auto wrong_res = wrong_key_store.get_secret(actor, "jwt.signing");
        expect(!wrong_res.has_value() &&
                   wrong_res.error().message.find(secret_val_a) == std::string::npos,
               "retired key fails cleanly without leaking plaintext");
      }
    }
  }

  cms::control::AuditLedger audit_ledger{*audit_pool, *app_pool};
  const auto e1 = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = "config.plan",
      .target_kind = "config_plan",
      .target_id = "p-1",
      .outcome = "succeeded",
      .metadata_json = R"({"b":2,"a":1,"password":"must-redact"})",
      .request_id = "req-a1",
      .idempotency_key = "",
  });
  const auto e2 = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = "config.apply",
      .target_kind = "config_version",
      .target_id = "2",
      .outcome = "succeeded",
      .metadata_json = R"({"nested":{"token":"hide-me","k":"v"},"long_key_name":true})",
      .request_id = "req-a2",
      .idempotency_key = "",
  });
  const auto e3 = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "",
      .action = "secret.rotate",
      .target_kind = "master_key",
      .target_id = "mk-v2",
      .outcome = "succeeded",
      .metadata_json = R"({"rewrapped":2,"neg_zero":-0.0,"big":1e20,"path":"/api/ok"})",
      .request_id = "req-a3",
      .idempotency_key = "",
  });
  expect(e1.has_value() && e2.has_value() && e3.has_value(), "3 audit entries appended");
  if (e1.has_value() && e2.has_value() && e3.has_value()) {
    expect(e1->prev_hash_hex == std::string(64, '0'), "genesis entry has 32 zero-byte prev_hash");
    expect(e2->prev_hash_hex == e1->entry_hash_hex, "entry 2 chains to entry 1");
    expect(e3->prev_hash_hex == e2->entry_hash_hex, "entry 3 chains to entry 2");
  }

  const auto e4 = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = "config.plan",
      .target_kind = "config_plan",
      .target_id = "p-2",
      .outcome = "failed",
      .metadata_json = R"({"note":"idempotent append"})",
      .request_id = "req-a4",
      .idempotency_key = "audit-idem-1",
  });
  const auto e4_replay = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = "config.plan",
      .target_kind = "config_plan",
      .target_id = "p-2",
      .outcome = "failed",
      .metadata_json = R"({"note":"idempotent append"})",
      .request_id = "req-a4",
      .idempotency_key = "audit-idem-1",
  });
  expect(e4.has_value() && e4_replay.has_value() && e4->seq == e4_replay->seq &&
             e4->entry_hash_hex == e4_replay->entry_hash_hex &&
             e4->prev_hash_hex == e4_replay->prev_hash_hex,
         "AppendAuditEntry idempotency replays the same seq and hashes");
  const auto e4_conflict = audit_ledger.append_entry(cms::control::AppendAuditInput{
      .actor = actor,
      .verified_mtls_peer_san = "",
      .claimed_source_service = "cmsctl",
      .action = "config.plan",
      .target_kind = "config_plan",
      .target_id = "p-different",
      .outcome = "failed",
      .metadata_json = R"({"note":"different content"})",
      .request_id = "req-a4",
      .idempotency_key = "audit-idem-1",
  });
  expect(!e4_conflict.has_value() &&
             e4_conflict.error().code == cms::ErrorCode::conflict,
         "AppendAuditEntry idempotency rejects a different request with the same key");

  const auto verified = audit_ledger.verify_chain(0, 0);
  expect(verified.has_value() && verified->valid && verified->checked_count == 4,
         "verify_chain confirms 4-entry hash chain");

  if (e4.has_value()) {
    cms::control::AuditListFilter filter;
    filter.page_size = 2;
    const auto page1 = audit_ledger.list_entries(filter);
    expect(page1.has_value() && page1->entries.size() == 2 && page1->has_more &&
               page1->total == 4 && !page1->next_page_token.empty(),
           "ListAuditEntries returns newest-first page with total and next token");
    if (page1.has_value() && page1->entries.size() == 2) {
      expect(page1->entries[0].seq == e4->seq && page1->entries[1].seq == e4->seq - 1,
             "ListAuditEntries orders by seq descending");
      cms::control::AuditListFilter next_filter;
      next_filter.page_size = 2;
      next_filter.page_token = page1->next_page_token;
      const auto page2 = audit_ledger.list_entries(next_filter);
      expect(page2.has_value() && page2->entries.size() == 2 && !page2->has_more &&
                 page2->total == 4,
             "ListAuditEntries page_token continues the listing");
    }
    cms::control::AuditListFilter by_action;
    by_action.action = "config.plan";
    by_action.actor_id = actor.principal_id;
    const auto filtered = audit_ledger.list_entries(by_action);
    expect(filtered.has_value() && filtered->total == 2 &&
               filtered->entries.size() == 2 &&
               filtered->entries[0].outcome == "failed",
           "ListAuditEntries exact action and actor_id filters apply");
    cms::control::AuditListFilter bad_filter;
    bad_filter.page_size = 500;
    expect(!audit_ledger.list_entries(bad_filter).has_value(),
           "ListAuditEntries rejects oversized page_size");
  }

  const auto kp = cms::crypto::Ed25519Keypair::generate();
  expect(kp.has_value(), "checkpoint Ed25519 keypair generated");
  if (kp.has_value() && e4.has_value()) {
    const cms::control::MutationCallContext cp_ctx{
        .caller_service = "cmsctl",
        .idempotency_key = "cp-idem-1",
        .request_id = "req-cp-1",
        .traceparent = "",
    };
    const auto cp = audit_ledger.create_checkpoint(actor, *kp, "audit-cp-k1", e4->seq, cp_ctx);
    const auto cp_replay =
        audit_ledger.create_checkpoint(actor, *kp, "audit-cp-k1", e4->seq, cp_ctx);
    expect(cp.has_value() && cp_replay.has_value() &&
               cp->checkpoint_id == cp_replay->checkpoint_id &&
               cp->ed25519_signature_base64 == cp_replay->ed25519_signature_base64,
           "CreateAuditCheckpoint idempotency replays the same signed checkpoint");
    const cms::control::MutationCallContext cp_conflict_ctx{
        .caller_service = "cmsctl",
        .idempotency_key = "cp-idem-1",
        .request_id = "req-cp-1",
        .traceparent = "",
    };
    const auto cp_conflict =
        audit_ledger.create_checkpoint(actor, *kp, "audit-cp-k1", e4->seq - 1, cp_conflict_ctx);
    expect(!cp_conflict.has_value() &&
               cp_conflict.error().code == cms::ErrorCode::conflict,
           "CreateAuditCheckpoint idempotency rejects a different request with the same key");
    expect(cp.has_value() && cp->from_seq == 1 && cp->to_seq == e4->seq,
           "audit checkpoint created over entries 1..4");
    if (cp.has_value()) {
      const auto tip = hex_to_bytes_32(cp->tip_hash_hex);
      const auto sig = base64_decode(cp->ed25519_signature_base64);
      expect(cms::control::verify_checkpoint_signature(kp->public_key(), cp->from_seq, cp->to_seq,
                                                       tip, sig),
             "stored audit checkpoint Ed25519 signature verifies");
    }
  }

  const auto default_rows = audit_ledger.count_default_partition_rows();
  expect(default_rows.has_value() && *default_rows == 0,
         "audit.audit_log_default partition has 0 rows");

  {
    auto conn = (*app_pool)->acquire();
    expect(conn.has_value(), "acquired app connection for idempotency checks");
    if (conn.has_value()) {
      auto ttl = conn->exec_params(
          "SELECT extract(epoch FROM (expires_at - created_at)) / 3600.0"
          "  FROM idempotency_keys WHERE rpc_name = 'AppendAuditEntry' LIMIT 1",
          {});
      expect(ttl.has_value() && ttl->row_count() == 1, "audit idempotency row exists");
      if (ttl.has_value() && ttl->row_count() == 1) {
        const std::string hours{ttl->text(0, 0)};
        expect(hours.starts_with("168") || hours.starts_with("167.99"),
               "idempotency retention is 7 days (168 hours)");
      }
      auto seeded = conn->exec_params(
          "INSERT INTO idempotency_keys ("
          "  caller_service, rpc_name, idempotency_key, response_ref, created_at, expires_at"
          ") VALUES ('cmsctl', 'PruneTest', 'expired-key', '{}',"
          "  now() - interval '2 days', now() - interval '1 day')",
          {});
      expect(seeded.has_value(), "seeded an expired idempotency key");
      const auto pruned = cms::control::prune_expired_idempotency_keys(*app_pool);
      expect(pruned.has_value() && *pruned >= 1,
             "prune_expired_idempotency_keys deletes expired rows");
      auto remaining = conn->exec_params(
          "SELECT count(*)::bigint FROM idempotency_keys"
          " WHERE caller_service = 'cmsctl' AND rpc_name = 'PruneTest'",
          {});
      expect(remaining.has_value() && remaining->text(0, 0) == "0",
             "expired idempotency key is gone after prune");
    }
  }

  {
    auto app_conn = (*app_pool)->acquire();
    if (app_conn.has_value()) {
      const auto bad_ins = app_conn->exec_params(
          "INSERT INTO audit.audit_log (source_service, actor_kind, actor_id, action,"
          " target_kind, target_id, outcome, request_id, prev_hash, entry_hash)"
          " VALUES ('x','peer_unix','u','a','t','1','succeeded','r', decode(repeat('00',32),'hex'),"
          " decode(repeat('00',32),'hex'))",
          {});
      expect(!bad_ins.has_value(), "cms_control_app cannot INSERT into audit.audit_log");
    }
    auto audit_conn = (*audit_pool)->acquire();
    if (audit_conn.has_value()) {
      const auto bad_del = audit_conn->exec_params("DELETE FROM audit.audit_log", {});
      expect(!bad_del.has_value(), "cms_control_audit_writer cannot DELETE from audit.audit_log");
    }
  }

  const char* tmp_env = std::getenv("TMPDIR");
  const std::filesystem::path base_tmp =
      (tmp_env != nullptr && tmp_env[0] != '\0') ? std::filesystem::path{tmp_env}
                                                 : std::filesystem::temp_directory_path();
  const std::filesystem::path sock_dir = base_tmp / ("cms-ctrl-uds-" + std::to_string(getpid()));
  const std::filesystem::path sock_path = sock_dir / "admin.sock";

  const auto my_uid = static_cast<std::uint32_t>(geteuid());
  cms::control::UdsServerConfig allow_cfg;
  allow_cfg.socket_path = sock_path.string();
  allow_cfg.allowed_uids = {my_uid};
  allow_cfg.timeout_ms = 3000;

  cms::control::UdsServerHandlers handlers;
  handlers.config_store = &config_store;
  handlers.audit_ledger = &audit_ledger;
  handlers.health_provider = []() {
    return std::vector<cms::control::ServiceHealthEntry>{
        {.service_name = "control", .healthy = true, .detail = "ok"},
    };
  };

  {
    cms::control::UdsServer server{allow_cfg, handlers};
    const auto bound = server.bind_and_listen();
    expect(bound.has_value(), "UdsServer bound AF_UNIX socket");
    if (bound.has_value()) {
      struct stat dir_st{};
      struct stat sock_st{};
      expect(stat(sock_dir.c_str(), &dir_st) == 0 && (dir_st.st_mode & 0777U) == 0750U,
             "UDS parent dir mode is 0750");
      expect(stat(sock_path.c_str(), &sock_st) == 0 && (sock_st.st_mode & 0777U) == 0660U,
             "UDS socket mode is 0660");
      const auto started = server.start();
      expect(started.has_value(), "UdsServer accept loop started");

      const std::string whoami = uds_round_trip(
          sock_path.string(),
          R"({"method":"WhoAmI","request_id":"req-uds-1","params":{"uid":0,"authorized":true}})");
      expect(whoami.find("\"authorized\":true") != std::string::npos, "authorized WhoAmI ok");
      expect(whoami.find("\"request_id\":\"req-uds-1\"") != std::string::npos,
             "x-request-id propagated on UDS reply");
      expect(whoami.find("\"traceparent\":\"00-") != std::string::npos,
             "traceparent generated and returned on UDS reply");

      const std::string verify_reply = uds_round_trip(
          sock_path.string(),
          R"({"method":"VerifyAuditChain","request_id":"req-uds-2","params":{"from_seq":0,"to_seq":0}})");
      expect(verify_reply.find("\"ok\":true") != std::string::npos &&
                 verify_reply.find("\"valid\":true") != std::string::npos,
             "UDS VerifyAuditChain succeeded");

      const std::string health_reply = uds_round_trip(
          sock_path.string(),
          R"({"method":"GetServiceHealth","request_id":"req-uds-3","params":{}})");
      expect(health_reply.find("\"service_name\":\"control\"") != std::string::npos,
             "UDS GetServiceHealth returned control entry");

      server.stop();
    }
  }

  {
    cms::control::UdsServerConfig deny_cfg = allow_cfg;
    deny_cfg.allowed_uids = {my_uid + 99999U};
    deny_cfg.allowed_gids = {};
    cms::control::UdsServer deny_server{deny_cfg, handlers};
    const auto bound = deny_server.bind_and_listen();
    expect(bound.has_value(), "deny UdsServer bound");
    if (bound.has_value() && deny_server.start().has_value()) {
      const std::string whoami = uds_round_trip(
          sock_path.string(),
          R"({"method":"WhoAmI","request_id":"req-deny-1","params":{"uid":0,"authorized":true}})");
      expect(whoami.find("\"ok\":false") != std::string::npos &&
                 whoami.find("\"code\":\"permission_denied\"") != std::string::npos &&
                 whoami.find("resolved_username") == std::string::npos,
             "unauthorized WhoAmI refused with permission_denied without leaking username");

      const std::string denied = uds_round_trip(
          sock_path.string(),
          R"({"method":"PlanConfig","request_id":"req-deny-2","params":{"desired_config_json":"{}","summary":"x"}})");
      expect(denied.find("\"ok\":false") != std::string::npos &&
                 denied.find("\"code\":\"permission_denied\"") != std::string::npos,
             "unauthorized UID refused with permission_denied");
      deny_server.stop();
    }
  }

  std::error_code rm_ec;
  std::filesystem::remove_all(sock_dir, rm_ec);
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "FAIL: sodium_init failed\n";
    return 1;
  }
  run_unit_tests();

  const char* app_dsn = std::getenv("CMS_WAVE2_CONTROL_APP_DSN");
  const char* audit_dsn = std::getenv("CMS_WAVE2_CONTROL_AUDIT_DSN");
  if (app_dsn != nullptr && app_dsn[0] != '\0' && audit_dsn != nullptr && audit_dsn[0] != '\0') {
    run_live_tests(app_dsn, audit_dsn);
  } else {
    std::cout << "control_test: live PG tests skipped (DSNs not set)\n";
  }

  if (g_failures > 0) {
    std::cerr << "control_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "control_test: PASS\n";
  return 0;
}
