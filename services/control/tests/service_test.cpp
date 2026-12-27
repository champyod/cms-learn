#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#include <sodium.h>
#include <grpcpp/grpcpp.h>

#include <cms/control/audit_ledger.hpp>
#include <cms/control/config_store.hpp>
#include <cms/control/secret_store.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/server.hpp>
#include <cms/v1/control.grpc.pb.h>

#include "grpc_service.hpp"

#include "key_material.hpp"
#include "service_config.hpp"
#include "time_util.hpp"

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

[[nodiscard]] auto env_map(const std::map<std::string, std::string, std::less<>>& values)
    -> cms::rpc::EnvLookup {
  return [values](std::string_view name) -> std::optional<std::string> {
    const auto it = values.find(std::string{name});
    if (it == values.end()) {
      return std::nullopt;
    }
    return it->second;
  };
}

template <class A, class B>
[[nodiscard]] auto bytes_equal(const A& left, const B& right) -> bool {
  return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin());
}

[[nodiscard]] auto base64_encode(std::span<const std::uint8_t> bytes) -> std::string {
  const auto max_len = sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_ORIGINAL);
  std::string out(max_len, '\0');
  sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(),
                    sodium_base64_VARIANT_ORIGINAL);
  while (!out.empty() && out.back() == '\0') {
    out.pop_back();
  }
  return out;
}

void run_dsn_tests() {
  auto uri_no_pw = cms::control::derive_audit_writer_dsn(
      "postgres://cms_control_app@database:5432/cms_control?sslmode=disable");
  expect(uri_no_pw.has_value() &&
             *uri_no_pw == "postgres://cms_control_audit_writer@database:5432/cms_control?sslmode=disable",
         "audit DSN derived from URI without password");

  auto uri_with_pw = cms::control::derive_audit_writer_dsn(
      "postgresql://cms_control_app:secret@db.example:5432/cms_control");
  expect(uri_with_pw.has_value() &&
             *uri_with_pw == "postgresql://cms_control_audit_writer@db.example:5432/cms_control",
         "audit DSN derived from URI strips embedded password");

  auto keyword = cms::control::derive_audit_writer_dsn(
      "host=database port=5432 dbname=cms_control user=cms_control_app password=hidden");
  expect(keyword.has_value() && keyword->find("user=cms_control_audit_writer") != std::string::npos &&
             keyword->find("password=") == std::string::npos &&
             keyword->find("host=database") != std::string::npos,
         "audit DSN derived from keyword DSN replaces user and drops password");

  auto no_user_uri = cms::control::derive_audit_writer_dsn("postgres://database:5432/cms_control");
  expect(!no_user_uri.has_value() &&
             no_user_uri.error().code == cms::ErrorCode::invalid_argument,
         "URI without user cannot derive audit DSN");

  auto no_user_keyword = cms::control::derive_audit_writer_dsn("host=database dbname=cms_control");
  expect(!no_user_keyword.has_value(),
         "keyword DSN without user cannot derive audit DSN");

  auto empty = cms::control::derive_audit_writer_dsn("");
  expect(!empty.has_value(), "empty DSN rejected");
}

void run_key_decode_tests() {
  std::array<std::uint8_t, 32> key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(i + 1);
  }
  const std::string raw{reinterpret_cast<const char*>(key.data()), key.size()};
  auto decoded_raw = cms::control::decode_master_key_material(raw, "TEST_KEY_FILE");
  expect(decoded_raw.has_value() && *decoded_raw == key, "master key decoded from raw 32 bytes");

  constexpr char HEX[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(64);
  for (const auto byte : key) {
    const std::uint32_t value = byte;
    hex.push_back(HEX[(value >> 4U) & 0x0FU]);
    hex.push_back(HEX[value & 0x0FU]);
  }
  auto decoded_hex = cms::control::decode_master_key_material(hex + "\n", "TEST_KEY_FILE");
  expect(decoded_hex.has_value() && *decoded_hex == key, "master key decoded from 64-char hex");

  const std::string b64 = base64_encode(key);
  auto decoded_b64 = cms::control::decode_master_key_material(b64 + "\n", "TEST_KEY_FILE");
  expect(decoded_b64.has_value() && *decoded_b64 == key, "master key decoded from base64");

  auto bad_len = cms::control::decode_master_key_material("short", "TEST_KEY_FILE");
  expect(!bad_len.has_value() && bad_len.error().code == cms::ErrorCode::invalid_argument &&
             bad_len.error().message.find("TEST_KEY_FILE") != std::string::npos,
         "malformed master key names the env variable");

  auto generated = cms::crypto::Ed25519Keypair::generate();
  expect(generated.has_value(), "ed25519 keypair generated");
  if (generated.has_value()) {
    const auto seed = generated->secret_key().first<cms::crypto::ED25519_SEED_BYTES>();
    auto from_seed = cms::control::decode_ed25519_key_material(
        std::string_view{reinterpret_cast<const char*>(seed.data()), seed.size()}, "TEST_SEED_FILE");
    expect(from_seed.has_value() &&
               bytes_equal(from_seed->public_key(), generated->public_key()),
           "ed25519 keypair derived from raw 32-byte seed");
    const auto secret = generated->secret_key();
    auto from_secret = cms::control::decode_ed25519_key_material(
        std::string_view{reinterpret_cast<const char*>(secret.data()), secret.size()},
        "TEST_SECRET_FILE");
    expect(from_secret.has_value() && bytes_equal(from_secret->public_key(), generated->public_key()),
           "ed25519 keypair loaded from raw 64-byte secret key");
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    const char* tmp = std::getenv("TMPDIR");
    const std::filesystem::path base =
        (tmp != nullptr && tmp[0] != '\0') ? std::filesystem::path{tmp}
                                            : std::filesystem::temp_directory_path();
    path = base / ("cms-control-service-test-" + std::to_string(static_cast<long long>(::getpid())) +
                   "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }

  auto write(const std::string& name, const std::string& contents) const -> std::string {
    const auto file = path / name;
    std::ofstream out{file, std::ios::binary};
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return file.string();
  }
};

void run_key_file_tests() {
  TempDir dir;
  std::array<std::uint8_t, 32> primary{};
  primary.fill(0x11);
  std::array<std::uint8_t, 32> previous{};
  previous.fill(0x22);

  cms::rpc::RuntimeConfig runtime;
  runtime.seal_master_key_file = dir.write("primary.key",
                                           std::string{reinterpret_cast<const char*>(primary.data()), 32});
  runtime.seal_master_key_id = "mk-v2";
  auto ring_only = cms::control::load_master_key_ring(runtime);
  expect(ring_only.has_value() && ring_only->primary_id() == "mk-v2" && !ring_only->has_previous(),
         "master key ring loaded from single raw key file");

  runtime.seal_master_key_previous_file =
      dir.write("previous.key", std::string{reinterpret_cast<const char*>(previous.data()), 32});
  runtime.seal_master_key_previous_id = "mk-v1";
  auto ring_dual = cms::control::load_master_key_ring(runtime);
  expect(ring_dual.has_value() && ring_dual->primary_id() == "mk-v2" &&
             ring_dual->has_previous() && ring_dual->previous_id() == "mk-v1",
         "dual master key ring loaded with previous key");

  runtime.seal_master_key_previous_file.clear();
  auto missing_prev_id = cms::control::load_master_key_ring(runtime);
  expect(!missing_prev_id.has_value(), "previous key file without id rejected");

  runtime.seal_master_key_file.clear();
  auto missing_primary = cms::control::load_master_key_ring(runtime);
  expect(!missing_primary.has_value(), "missing primary key file env rejected");

  runtime.seal_master_key_file = dir.write("bad.key", "too-short");
  runtime.seal_master_key_previous_id.clear();
  auto missing_prev_file = cms::control::load_master_key_ring(runtime);
  expect(!missing_prev_file.has_value(), "previous key id without file rejected");

  auto kp = cms::crypto::Ed25519Keypair::generate();
  expect(kp.has_value(), "checkpoint keypair generated");
  if (kp.has_value()) {
    const auto seed = kp->secret_key().first<cms::crypto::ED25519_SEED_BYTES>();
    cms::rpc::RuntimeConfig key_runtime;
    key_runtime.audit_checkpoint_signing_key_file = dir.write(
        "cp.key", std::string{reinterpret_cast<const char*>(seed.data()), seed.size()});
    key_runtime.audit_checkpoint_signing_key_id = "audit-cp-k1";
    auto loaded = cms::control::load_checkpoint_signing_key(key_runtime);
    expect(loaded.has_value() && loaded->key_id == "audit-cp-k1" &&
               bytes_equal(loaded->keypair.public_key(), kp->public_key()),
           "checkpoint signing key loaded from raw seed");
    key_runtime.audit_checkpoint_signing_key_id.clear();
    auto missing_id = cms::control::load_checkpoint_signing_key(key_runtime);
    expect(!missing_id.has_value(), "checkpoint signing key id is required");
  }
}

void run_service_config_tests() {
  const std::map<std::string, std::string, std::less<>> base{
      {"CMS_SERVICE", "control"},
      {"CMS_GRPC_LISTEN_ADDR", "0.0.0.0:8443"},
      {"CMS_MTLS_IDENTITY", "cms-control"},
      {"DATABASE_URL", "postgres://cms_control_app@database:5432/cms_control"},
      {"CMS_ADMIN_SOCKET", "/run/cmslearn/admin.sock"},
  };
  auto loaded = cms::control::load_control_service_config_from_env(env_map(base));
  expect(loaded.has_value() && loaded->audit_database_url ==
                                   "postgres://cms_control_audit_writer@database:5432/cms_control",
         "service config derives audit writer DSN from DATABASE_URL");
  if (loaded.has_value()) {
    expect(loaded->admin_allowed_uids.size() == 1 && loaded->admin_allowed_uids[0] == 0 &&
               loaded->admin_allowed_gids.empty(),
           "default UDS allowlist admits only uid 0");
    auto audit_pool_cfg = cms::rpc::make_pg_pool_config(
        loaded->audit_database_url, loaded->audit_pool_max_connections, "cms-control-audit");
    expect(audit_pool_cfg.has_value() && audit_pool_cfg->min_connections >= 1 &&
               audit_pool_cfg->dsn == loaded->audit_database_url &&
               audit_pool_cfg->dsn.find("cms_control_audit_writer") != std::string::npos,
           "derived audit writer DSN builds a valid pool config");
  }

  auto explicit_map = base;
  explicit_map["CMS_CONTROL_AUDIT_DATABASE_URL"] =
      "postgres://cms_control_audit_writer@database:5432/cms_control";
  explicit_map["CMS_CONTROL_UDS_ALLOWED_UIDS"] = "0, 1001";
  explicit_map["CMS_CONTROL_UDS_ALLOWED_GIDS"] = "2000";
  auto explicit_cfg = cms::control::load_control_service_config_from_env(env_map(explicit_map));
  expect(explicit_cfg.has_value() && explicit_cfg->admin_allowed_uids.size() == 2 &&
             explicit_cfg->admin_allowed_gids.size() == 1 &&
             explicit_cfg->admin_allowed_gids[0] == 2000,
         "explicit audit DSN and UDS allowlists parsed");

  auto bad_ids = base;
  bad_ids["CMS_CONTROL_UDS_ALLOWED_UIDS"] = "0,not-a-number";
  auto bad_cfg = cms::control::load_control_service_config_from_env(env_map(bad_ids));
  expect(!bad_cfg.has_value() && bad_cfg.error().message.find("CMS_CONTROL_UDS_ALLOWED_UIDS") !=
                                     std::string::npos,
         "malformed UDS allowlist names the env variable");

  auto wrong_service = base;
  wrong_service["CMS_SERVICE"] = "gateway";
  wrong_service["CMS_MTLS_IDENTITY"] = "cms-gateway";
  auto wrong = cms::control::load_control_service_config_from_env(env_map(wrong_service));
  expect(!wrong.has_value(), "CMS_SERVICE must be control");
}

void run_time_tests() {
  auto ts = cms::control::parse_postgres_timestamptz("2026-12-24 16:00:00.123456+00");
  expect(ts.has_value() && ts->seconds() == 1798128000 && ts->nanos() == 123456000,
         "postgres timestamptz UTC parsed");
  auto offset = cms::control::parse_postgres_timestamptz("2026-12-24 23:00:00+07");
  expect(offset.has_value() && offset->seconds() == 1798128000, "postgres timestamptz offset parsed");
  auto round = cms::control::timestamp_to_unix_micros(*ts);
  expect(round.has_value() && *round == 1798128000LL * 1000000LL + 123456LL,
         "protobuf timestamp converts back to microseconds");
  auto bad = cms::control::parse_postgres_timestamptz("not-a-timestamp");
  expect(!bad.has_value(), "malformed postgres timestamp rejected");
}


auto base64_decode_local(std::string_view encoded) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out(encoded.size() + 4);
  std::size_t bin_len = 0;
  if (sodium_base642bin(out.data(), out.size(), encoded.data(), encoded.size(), nullptr, &bin_len,
                        nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
    return {};
  }
  out.resize(bin_len);
  return out;
}

auto hex_decode_local(std::string_view hex) -> std::array<std::uint8_t, 32> {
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
    const std::uint32_t hi = nib(hex[i * 2]);
    const std::uint32_t lo = nib(hex[(i * 2) + 1]);
    out[i] = static_cast<std::uint8_t>((hi << 4U) | lo);
  }
  return out;
}

auto run_shell(const std::string& command) -> bool { return std::system(command.c_str()) == 0; }

struct GrpcCertFixtures {
  std::filesystem::path dir;
  bool ok{false};

  GrpcCertFixtures() {
    const char* tmp = std::getenv("TMPDIR");
    const std::filesystem::path base =
        (tmp != nullptr && tmp[0] != '\0') ? std::filesystem::path{tmp}
                                            : std::filesystem::temp_directory_path();
    dir = base / ("cms-control-grpc-test-" + std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
  }

  ~GrpcCertFixtures() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  auto issue(const std::string& name, const std::string& san) -> bool {
    const auto prefix = (dir / name).string();
    if (!run_shell("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_shell("openssl req -new -key " + prefix + ".key -out " + prefix +
                   ".csr -subj /CN=" + san + " >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "subjectAltName=DNS:" << san << "\nbasicConstraints=CA:FALSE\n";
    }
    return run_shell("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / "ca.crt").string() +
                     " -CAkey " + (dir / "ca.key").string() + " -CAcreateserial -out " + prefix +
                     ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
  }

  auto generate() -> bool {
    if (!run_shell("openssl genrsa -out " + (dir / "ca.key").string() + " 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_shell("openssl req -x509 -new -key " + (dir / "ca.key").string() + " -out " +
                   (dir / "ca.crt").string() + " -days 2 -subj /CN=cms-control-test-ca >/dev/null 2>&1")) {
      return false;
    }
    ok = issue("server", "cms-control") && issue("client", "cms-gateway") &&
         issue("bank", "cms-bank");
    return ok;
  }

  auto tls(const std::string& name, const std::string& identity) const -> cms::rpc::MtlsConfig {
    return cms::rpc::MtlsConfig{
        .cert_path = (dir / (name + ".crt")).string(),
        .key_path = (dir / (name + ".key")).string(),
        .ca_bundle_path = (dir / "ca.crt").string(),
        .refresh_interval_seconds = 30,
        .allowed_peer_sans = {},
        .identity = identity,
    };
  }
};

auto mint_assertion_for(const cms::crypto::Ed25519Keypair& keypair, std::string_view sub,
                        std::string_view actor_kind, const std::vector<std::string>& caps,
                        std::string_view peer_san, std::uint32_t jti_counter)
    -> cms::Result<std::string> {
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  cms::crypto::AssertionClaims claims;
  claims.iss = "cms-auth";
  claims.aud = "control";
  claims.sub = std::string{sub};
  claims.actor_kind = std::string{actor_kind};
  claims.caps = caps;
  claims.iat = now;
  claims.exp = now + 120;
  claims.jti = "jti-" + std::to_string(jti_counter);
  claims.peer_san = std::string{peer_san};
  claims.kid = "test-kid";
  return cms::crypto::mint_assertion(keypair, claims);
}

struct ClientHandle {
  std::shared_ptr<grpc::Channel> channel;
  std::unique_ptr<cms::v1::ControlService::Stub> stub;
};

auto make_client(const cms::rpc::MtlsConfig& client_tls, int port, std::string token)
    -> cms::Result<ClientHandle> {
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  auto channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = "127.0.0.1:" + std::to_string(port),
      .mtls = client_tls,
      .expected_peer_san = "cms-control",
      .target_service = "control",
      .assertion_provider = std::make_shared<cms::rpc::StaticAssertionProvider>(std::move(token), now + 300),
      .default_call = {},
  });
  if (!channel.has_value()) {
    return std::unexpected(channel.error());
  }
  ClientHandle handle;
  handle.channel = *channel;
  handle.stub = cms::v1::ControlService::NewStub(handle.channel);
  return handle;
}

auto run_live_grpc_tests(std::string_view app_dsn, std::string_view audit_dsn) -> void {
  GrpcCertFixtures certs;
  expect(certs.generate(), "runtime OpenSSL CA and cms-control/cms-gateway certs generated");
  if (!certs.ok) {
    return;
  }
  cms::db::PoolConfig app_cfg;
  app_cfg.dsn = std::string{app_dsn};
  app_cfg.min_connections = 1;
  app_cfg.max_connections = 4;
  app_cfg.acquire_timeout_ms = 3000;
  app_cfg.statement_timeout_ms = 5000;
  app_cfg.application_name = "cms_control_grpc_test_app";
  cms::db::PoolConfig audit_cfg = app_cfg;
  audit_cfg.dsn = std::string{audit_dsn};
  audit_cfg.application_name = "cms_control_grpc_test_audit";
  auto app_pool = cms::db::PgPool::create(app_cfg);
  auto audit_pool = cms::db::PgPool::create(audit_cfg);
  expect(app_pool.has_value() && audit_pool.has_value(), "live app and audit pools connected");
  if (!app_pool.has_value() || !audit_pool.has_value()) {
    return;
  }

  cms::authz::ActorContext bootstrap_actor;
  bootstrap_actor.principal_id = "unix:0:bootstrap";
  bootstrap_actor.kind = cms::authz::ActorKind::peer_unix;
  bootstrap_actor.effective_caps.grant(cms::authz::Capability::settings_read);
  bootstrap_actor.effective_caps.grant(cms::authz::Capability::settings_write);
  bootstrap_actor.effective_caps.grant(cms::authz::Capability::settings_secret_write);
  bootstrap_actor.effective_caps.grant(cms::authz::Capability::audit_read);
  bootstrap_actor.service_name = "cmsctl";

  cms::control::ConfigStore config_store{*app_pool};
  auto initial = config_store.ensure_initial_version(
      bootstrap_actor,
      R"({"api.maintenance_mode":false,"api.rate_limit_rpm":100,"site.default_locale":"en"})",
      "grpc test bootstrap");
  expect(initial.has_value(), "initial active config snapshot available");
  if (!initial.has_value()) {
    return;
  }

  std::array<std::uint8_t, 32> key1{};
  key1.fill(0x31);
  std::array<std::uint8_t, 32> key2{};
  key2.fill(0x32);
  auto mk1 = cms::crypto::MasterKey::from_bytes("mk-v1", key1);
  auto mk2 = cms::crypto::MasterKey::from_bytes("mk-v2", key2);
  auto mk1_copy = cms::crypto::MasterKey::from_bytes("mk-v1", key1);
  expect(mk1.has_value() && mk2.has_value() && mk1_copy.has_value(), "master keys created");
  if (!mk1.has_value() || !mk2.has_value() || !mk1_copy.has_value()) {
    return;
  }
  auto ring1 = cms::crypto::MasterKeyRing::create(*mk1);
  auto ring_dual = cms::crypto::MasterKeyRing::create(*mk2, *mk1_copy);
  expect(ring1.has_value() && ring_dual.has_value(), "seal rings created");
  if (!ring1.has_value() || !ring_dual.has_value()) {
    return;
  }
  cms::control::SecretStore secret_store{*app_pool, *ring1};
  cms::control::AuditLedger audit_ledger{*audit_pool, *app_pool};
  auto checkpoint_key = cms::crypto::Ed25519Keypair::generate();
  auto auth_key = cms::crypto::Ed25519Keypair::generate();
  expect(checkpoint_key.has_value() && auth_key.has_value(), "ed25519 keypairs generated");
  if (!checkpoint_key.has_value() || !auth_key.has_value()) {
    return;
  }
  cms::control::ControlServiceImpl service{
      config_store,
      secret_store,
      audit_ledger,
      *ring_dual,
      *checkpoint_key,
      "audit-cp-test",
      []() -> std::vector<cms::control::ServiceHealthEntry> {
        return {cms::control::ServiceHealthEntry{
            .service_name = "control", .healthy = true, .detail = "ok"}};
      }};
  auto key_source = std::make_shared<cms::rpc::StaticKeySource>();
  key_source->add_keypair("test-kid", *auth_key);

  cms::rpc::RpcServerConfig server_config;
  server_config.listen_addr = "127.0.0.1:0";
  server_config.service_name = "control";
  server_config.mtls = certs.tls("server", "cms-control");
  server_config.assertion_issuer = "cms-auth";
  server_config.key_source = key_source;
  server_config.allowed_peer_sans.push_back("cms-bank");
  server_config.allowed_peer_sans.push_back("cms-gateway");
  server_config.enable_health = false;
  server_config.enable_reflection = false;
  cms::rpc::RpcServer server{server_config};
  server.register_service(&service);
  auto running = server.start();
  expect(running.has_value(), "mTLS ControlService gRPC server started");
  if (!running.has_value()) {
    return;
  }
  const int port = server.bound_port();
  const auto client_tls = certs.tls("client", "cms-gateway");
  std::uint32_t jti_counter = 1;

  auto make_stub = [&](std::string_view sub, std::string_view actor_kind,
                       const std::vector<std::string>& caps,
                       std::string_view peer_san = "cms-gateway")
      -> std::optional<ClientHandle> {
    auto token = mint_assertion_for(*auth_key, sub, actor_kind, caps, peer_san, jti_counter++);
    if (!token.has_value()) {
      expect(false, "test assertion minted");
      return std::nullopt;
    }
    auto client = make_client(client_tls, port, *token);
    if (!client.has_value()) {
      expect(false, "test client channel created");
      return std::nullopt;
    }
    return std::move(*client);
  };
  auto set_deadline = [](grpc::ClientContext& ctx) {
    ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(10));
  };

  const std::vector<std::string> admin_caps{"settings:read", "settings:write",
                                            "settings:secret_write", "audit:read"};
  auto admin = make_stub("admin-1", "admin", admin_caps);
  expect(admin.has_value(), "admin stub created");
  if (!admin.has_value()) {
    (*running)->Shutdown();
    return;
  }

  int64_t active_version = initial->version;
  grpc::ClientContext snap_ctx;
  set_deadline(snap_ctx);
  cms::v1::GetActiveSnapshotRequest snap_req;
  snap_req.set_known_version(0);
  cms::v1::GetActiveSnapshotResponse snap_resp;
  auto snap_status = admin->stub->GetActiveSnapshot(&snap_ctx, snap_req, &snap_resp);
  expect(snap_status.ok(), "GetActiveSnapshot succeeds over mTLS + assertion");
  expect(snap_resp.active_version() == active_version && !snap_resp.unchanged() &&
             snap_resp.settings_size() == 3 && !snap_resp.snapshot_digest_sha256().empty() &&
             snap_resp.applied_at().seconds() > 0,
         "GetActiveSnapshot expands settings with version, digest, and applied_at");
  bool rate_ok = false;
  bool locale_ok = false;
  for (const auto& setting : snap_resp.settings()) {
    if (setting.key() == "api.rate_limit_rpm") {
      rate_ok = setting.value_json() == "100" &&
                setting.tier() == cms::v1::SETTING_TIER_RUNTIME && setting.hot_reloadable();
    }
    if (setting.key() == "site.default_locale") {
      locale_ok = setting.value_json() == "\"en\"" &&
                  setting.tier() == cms::v1::SETTING_TIER_OPERATOR && setting.hot_reloadable();
    }
  }
  expect(rate_ok && locale_ok, "SettingValue values/tiers/hot_reloadable match registry");
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::GetActiveSnapshotRequest req;
    req.set_known_version(active_version);
    cms::v1::GetActiveSnapshotResponse resp;
    auto status = admin->stub->GetActiveSnapshot(&ctx, req, &resp);
    expect(status.ok() && resp.unchanged() && resp.settings_size() == 0,
           "GetActiveSnapshot known_version reports unchanged without settings");
  }

  cms::v1::PlanConfigRequest plan_req;
  plan_req.set_idempotency_key("grpc-plan-1");
  plan_req.set_desired_config_json(
      R"({"api.maintenance_mode":true,"api.rate_limit_rpm":250,"site.default_locale":"th"})");
  plan_req.set_summary("raise rate limit");
  cms::v1::PlanConfigResponse plan_resp;
  std::string plan_id;
  std::string plan_digest;
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    auto status = admin->stub->PlanConfig(&ctx, plan_req, &plan_resp);
    expect(status.ok() && !plan_resp.plan_id().empty() && plan_resp.base_version() == active_version &&
               plan_resp.diffs_size() == 3 && !plan_resp.plan_digest_sha256().empty() &&
               plan_resp.validation_errors_size() == 0,
           "PlanConfig returns plan with diffs and digest");
    plan_id = plan_resp.plan_id();
    plan_digest = plan_resp.plan_digest_sha256();
  }
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::PlanConfigResponse replay_resp;
    auto status = admin->stub->PlanConfig(&ctx, plan_req, &replay_resp);
    expect(status.ok() && replay_resp.plan_id() == plan_id && replay_resp.diffs_size() == 3,
           "PlanConfig idempotency replays the same plan");
  }
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::PlanConfigRequest bad_req;
    bad_req.set_idempotency_key("grpc-plan-bad");
    bad_req.set_desired_config_json(R"({"api.rate_limit_rpm":5})");
    bad_req.set_summary("invalid value");
    cms::v1::PlanConfigResponse bad_resp;
    auto status = admin->stub->PlanConfig(&ctx, bad_req, &bad_resp);
    expect(status.ok() && bad_resp.validation_errors_size() == 1 &&
               bad_resp.plan_id().empty(),
           "PlanConfig reports schema validation errors in response");
  }
  if (plan_id.empty() || plan_digest.empty()) {
    (*running)->Shutdown();
    return;
  }

  {
    cms::v1::ApplyConfigRequest apply_req;
    apply_req.set_idempotency_key("grpc-apply-1");
    apply_req.set_plan_id(plan_id);
    apply_req.set_expected_plan_digest_sha256(plan_digest);
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::ApplyConfigResponse apply_resp;
    auto status = admin->stub->ApplyConfig(&ctx, apply_req, &apply_resp);
    expect(status.ok() && apply_resp.active_version() == active_version + 1 &&
               !apply_resp.snapshot_digest_sha256().empty() &&
               apply_resp.applied_at().seconds() > 0,
           "ApplyConfig activates the planned version");
    active_version = apply_resp.active_version();

    grpc::ClientContext replay_ctx;
    set_deadline(replay_ctx);
    cms::v1::ApplyConfigResponse replay_resp;
    auto replay_status = admin->stub->ApplyConfig(&replay_ctx, apply_req, &replay_resp);
    expect(replay_status.ok() && replay_resp.active_version() == active_version,
           "ApplyConfig idempotency replays the same active version");
  }
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::DiffConfigRequest diff_req;
    diff_req.set_from_version(initial->version);
    diff_req.set_to_version(active_version);
    cms::v1::DiffConfigResponse diff_resp;
    auto status = admin->stub->DiffConfig(&ctx, diff_req, &diff_resp);
    expect(status.ok() && diff_resp.diffs_size() == 3, "DiffConfig reports version diff entries");
  }
  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::GetActiveSnapshotRequest req;
    req.set_known_version(active_version);
    cms::v1::GetActiveSnapshotResponse resp;
    auto status = admin->stub->GetActiveSnapshot(&ctx, req, &resp);
    expect(status.ok() && resp.unchanged(), "active version advanced after ApplyConfig");
  }

  {
    cms::v1::PutSealedSecretRequest put_req;
    put_req.set_idempotency_key("grpc-put-1");
    put_req.set_secret_key("jwt.signing");
    put_req.set_plaintext_value("super-secret-value");
    put_req.set_reason("initial");
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::PutSealedSecretResponse put_resp;
    auto status = admin->stub->PutSealedSecret(&ctx, put_req, &put_resp);
    expect(status.ok() && put_resp.secret_key() == "jwt.signing" && put_resp.key_version() == 1 &&
               put_resp.master_key_id() == "mk-v1" && put_resp.updated_at().seconds() > 0,
           "PutSealedSecret seals under the active master key");
    grpc::ClientContext replay_ctx;
    set_deadline(replay_ctx);
    cms::v1::PutSealedSecretResponse replay_resp;
    auto replay_status =
        admin->stub->PutSealedSecret(&replay_ctx, put_req, &replay_resp);
    expect(replay_status.ok() && replay_resp.key_version() == put_resp.key_version() &&
               replay_resp.master_key_id() == put_resp.master_key_id(),
           "PutSealedSecret idempotency replays the same metadata");
  }
  {
    cms::v1::RotateSealKeyRequest rot_req;
    rot_req.set_idempotency_key("grpc-rot-1");
    rot_req.set_new_master_key_id("mk-v2");
    rot_req.set_reason("rotate to mk-v2");
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::RotateSealKeyResponse rot_resp;
    auto status = admin->stub->RotateSealKey(&ctx, rot_req, &rot_resp);
    expect(status.ok() && rot_resp.active_master_key_id() == "mk-v2" &&
               rot_resp.rewrapped_secret_count() == 1,
           "RotateSealKey rewraps secrets under the loaded primary key");
    grpc::ClientContext replay_ctx;
    set_deadline(replay_ctx);
    cms::v1::RotateSealKeyResponse replay_resp;
    auto replay_status =
        admin->stub->RotateSealKey(&replay_ctx, rot_req, &replay_resp);
    expect(replay_status.ok() && replay_resp.active_master_key_id() == "mk-v2" &&
               replay_resp.rewrapped_secret_count() == 1,
           "RotateSealKey idempotency replays the rotation result");
    grpc::ClientContext bad_ctx;
    set_deadline(bad_ctx);
    cms::v1::RotateSealKeyRequest bad_req;
    bad_req.set_idempotency_key("grpc-rot-bad");
    bad_req.set_new_master_key_id("mk-unknown");
    cms::v1::RotateSealKeyResponse bad_resp;
    auto bad_status = admin->stub->RotateSealKey(&bad_ctx, bad_req, &bad_resp);
    expect(!bad_status.ok() && bad_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
           "RotateSealKey rejects unknown new_master_key_id");
    auto opened = secret_store.get_secret(bootstrap_actor, "jwt.signing");
    expect(opened.has_value() && *opened == "super-secret-value",
           "sealed secret decrypts after rotation");
  }

  std::int64_t appended_seq = 0;
  std::string appended_hash;
  {
    cms::v1::AppendAuditEntryRequest append_req;
    append_req.set_idempotency_key("grpc-audit-1");
    append_req.set_source_service("cms-gateway");
    append_req.mutable_actor()->set_kind(cms::v1::ACTOR_KIND_ADMIN);
    append_req.mutable_actor()->set_id("admin-1");
    append_req.set_action("config.apply");
    append_req.set_target_kind("config_version");
    append_req.set_target_id(std::to_string(active_version));
    append_req.set_outcome(cms::v1::AUDIT_OUTCOME_SUCCEEDED);
    append_req.set_metadata_json(R"({"password":"hide-me","note":"ok"})");
    append_req.set_request_id("req-append-1");
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::AppendAuditEntryResponse append_resp;
    auto status = admin->stub->AppendAuditEntry(&ctx, append_req, &append_resp);
    expect(status.ok() && append_resp.seq() > 0 &&
               append_resp.entry_hash_hex().size() == 64 &&
               append_resp.prev_hash_hex().size() == 64 &&
               append_resp.recorded_at().seconds() > 0,
           "AppendAuditEntry records chained entry bound to peer SAN");
    appended_seq = append_resp.seq();
    appended_hash = append_resp.entry_hash_hex();
    grpc::ClientContext replay_ctx;
    set_deadline(replay_ctx);
    cms::v1::AppendAuditEntryResponse replay_resp;
    auto replay_status =
        admin->stub->AppendAuditEntry(&replay_ctx, append_req, &replay_resp);
    expect(replay_status.ok() && replay_resp.seq() == appended_seq &&
               replay_resp.entry_hash_hex() == appended_hash,
           "AppendAuditEntry idempotency replays the same seq and entry hash");

    grpc::ClientContext content_ctx;
    set_deadline(content_ctx);
    auto content_req = append_req;
    content_req.set_target_id("999");
    cms::v1::AppendAuditEntryResponse content_resp;
    auto content_status =
        admin->stub->AppendAuditEntry(&content_ctx, content_req, &content_resp);
    expect(!content_status.ok() &&
               content_status.error_code() == grpc::StatusCode::ABORTED,
           "AppendAuditEntry idempotency rejects changed request content");

    grpc::ClientContext actor_ctx;
    set_deadline(actor_ctx);
    auto actor_req = append_req;
    actor_req.set_idempotency_key("grpc-audit-actor-mismatch");
    actor_req.mutable_actor()->set_id("admin-2");
    cms::v1::AppendAuditEntryResponse actor_resp;
    auto actor_status = admin->stub->AppendAuditEntry(&actor_ctx, actor_req, &actor_resp);
    expect(!actor_status.ok() &&
               actor_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "AppendAuditEntry rejects actor that does not match verified assertion");

    grpc::ClientContext mismatch_ctx;
    set_deadline(mismatch_ctx);
    auto mismatch_req = append_req;
    mismatch_req.set_idempotency_key("grpc-audit-mismatch");
    mismatch_req.set_source_service("cms-bank");
    cms::v1::AppendAuditEntryResponse mismatch_resp;
    auto mismatch_status =
        admin->stub->AppendAuditEntry(&mismatch_ctx, mismatch_req, &mismatch_resp);
    expect(!mismatch_status.ok() &&
               mismatch_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "AppendAuditEntry rejects source_service that does not match verified peer SAN");

    grpc::ClientContext peer_ctx;
    set_deadline(peer_ctx);
    auto peer_req = append_req;
    peer_req.set_idempotency_key("grpc-audit-peer");
    peer_req.mutable_actor()->set_kind(cms::v1::ACTOR_KIND_PEER_UNIX);
    cms::v1::AppendAuditEntryResponse peer_resp;
    auto peer_status = admin->stub->AppendAuditEntry(&peer_ctx, peer_req, &peer_resp);
    expect(!peer_status.ok() &&
               peer_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "AppendAuditEntry rejects peer_unix actor kind over network");
  }

  {
    auto bank_token = mint_assertion_for(*auth_key, "svc-bank", "service", {"content:read"},
                                         "cms-bank", jti_counter++);
    expect(bank_token.has_value(), "bank assertion minted");
    if (bank_token.has_value()) {
      auto bank_client = make_client(certs.tls("bank", "cms-bank"), port, *bank_token);
      expect(bank_client.has_value(), "bank mTLS client created");
      if (bank_client.has_value()) {
        cms::v1::AppendAuditEntryRequest bank_req;
        bank_req.set_idempotency_key("grpc-audit-bank-1");
        bank_req.set_source_service("cms-bank");
        bank_req.mutable_actor()->set_kind(cms::v1::ACTOR_KIND_SERVICE);
        bank_req.mutable_actor()->set_id("svc-bank");
        bank_req.set_action("bank.task.view");
        bank_req.set_target_kind("task");
        bank_req.set_target_id("task-1");
        bank_req.set_outcome(cms::v1::AUDIT_OUTCOME_SUCCEEDED);
        bank_req.set_metadata_json("{}");
        bank_req.set_request_id("req-bank-1");
        grpc::ClientContext ctx;
        set_deadline(ctx);
        cms::v1::AppendAuditEntryResponse resp;
        auto status = bank_client->stub->AppendAuditEntry(&ctx, bank_req, &resp);
        expect(!status.ok() &&
                   status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
               "AppendAuditEntry denies callers outside the service allowlist");
      }
    }
  }

  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::ListAuditEntriesRequest list_req;
    list_req.mutable_page()->set_page_size(2);
    cms::v1::ListAuditEntriesResponse list_resp;
    auto status = admin->stub->ListAuditEntries(&ctx, list_req, &list_resp);
    expect(status.ok() && list_resp.entries_size() == 2 &&
               list_resp.page_info().has_more() && !list_resp.page_info().next_page_token().empty() &&
               list_resp.total() >= 5 &&
               list_resp.entries(0).seq() == appended_seq &&
               list_resp.entries(0).actor().id() == "admin-1" &&
               list_resp.entries(0).outcome() == cms::v1::AUDIT_OUTCOME_SUCCEEDED &&
               list_resp.entries(0).recorded_at().seconds() > 0,
           "ListAuditEntries returns newest-first page with total and token");
    grpc::ClientContext next_ctx;
    set_deadline(next_ctx);
    cms::v1::ListAuditEntriesRequest next_req;
    next_req.mutable_page()->set_page_size(2);
    next_req.mutable_page()->set_page_token(list_resp.page_info().next_page_token());
    cms::v1::ListAuditEntriesResponse next_resp;
    auto next_status = admin->stub->ListAuditEntries(&next_ctx, next_req, &next_resp);
    expect(next_status.ok() && next_resp.entries_size() == 2 &&
               next_resp.entries(0).seq() < list_resp.entries(1).seq(),
           "ListAuditEntries page_token continues without overlap");
    grpc::ClientContext filter_ctx;
    set_deadline(filter_ctx);
    cms::v1::ListAuditEntriesRequest filter_req;
    filter_req.set_action("config.apply");
    filter_req.set_actor_id("admin-1");
    filter_req.set_outcome(cms::v1::AUDIT_OUTCOME_SUCCEEDED);
    filter_req.mutable_page()->set_page_size(50);
    cms::v1::ListAuditEntriesResponse filter_resp;
    auto filter_status = admin->stub->ListAuditEntries(&filter_ctx, filter_req, &filter_resp);
    expect(filter_status.ok() && filter_resp.total() >= 1 &&
               filter_resp.entries_size() >= 1 &&
               filter_resp.entries(0).outcome() == cms::v1::AUDIT_OUTCOME_SUCCEEDED &&
               filter_resp.entries(0).action() == "config.apply",
           "ListAuditEntries exact action/actor/outcome filters apply");
    grpc::ClientContext source_ctx;
    set_deadline(source_ctx);
    cms::v1::ListAuditEntriesRequest source_req;
    source_req.set_source_service("cms-gateway");
    source_req.set_actor_id("admin-1");
    source_req.mutable_page()->set_page_size(50);
    cms::v1::ListAuditEntriesResponse source_resp;
    auto source_status = admin->stub->ListAuditEntries(&source_ctx, source_req, &source_resp);
    expect(source_status.ok() && source_resp.total() >= 1,
           "ListAuditEntries source_service filter applies");
  }

  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::VerifyAuditChainRequest verify_req;
    cms::v1::VerifyAuditChainResponse verify_resp;
    auto status = admin->stub->VerifyAuditChain(&ctx, verify_req, &verify_resp);
    expect(status.ok() && verify_resp.valid() && verify_resp.checked_count() >= 5 &&
               verify_resp.broken_at_seq() == 0,
           "VerifyAuditChain confirms the hash chain over mTLS");
  }

  {
    cms::v1::CreateAuditCheckpointRequest cp_req;
    cp_req.set_idempotency_key("grpc-cp-1");
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::CreateAuditCheckpointResponse cp_resp;
    auto status = admin->stub->CreateAuditCheckpoint(&ctx, cp_req, &cp_resp);
    expect(status.ok() && !cp_resp.checkpoint_id().empty() && cp_resp.from_seq() == 1 &&
               cp_resp.to_seq() >= appended_seq &&
               cp_resp.tip_hash_hex().size() == 64 &&
               cp_resp.signing_key_id() == "audit-cp-test" &&
               cp_resp.created_at().seconds() > 0,
           "CreateAuditCheckpoint signs a checkpoint over new entries");
    const auto tip = hex_decode_local(cp_resp.tip_hash_hex());
    const auto sig = base64_decode_local(cp_resp.ed25519_signature_base64());
    expect(sig.size() == 64 &&
               cms::control::verify_checkpoint_signature(checkpoint_key->public_key(),
                                                         cp_resp.from_seq(), cp_resp.to_seq(), tip,
                                                         sig),
           "CreateAuditCheckpoint Ed25519 signature verifies");
    grpc::ClientContext replay_ctx;
    set_deadline(replay_ctx);
    cms::v1::CreateAuditCheckpointResponse replay_resp;
    auto replay_status =
        admin->stub->CreateAuditCheckpoint(&replay_ctx, cp_req, &replay_resp);
    expect(replay_status.ok() && replay_resp.checkpoint_id() == cp_resp.checkpoint_id() &&
               replay_resp.ed25519_signature_base64() == cp_resp.ed25519_signature_base64(),
           "CreateAuditCheckpoint idempotency replays the same signed checkpoint");
    grpc::ClientContext conflict_ctx;
    set_deadline(conflict_ctx);
    auto conflict_req = cp_req;
    conflict_req.set_up_to_seq(1);
    cms::v1::CreateAuditCheckpointResponse conflict_resp;
    auto conflict_status =
        admin->stub->CreateAuditCheckpoint(&conflict_ctx, conflict_req, &conflict_resp);
    expect(!conflict_status.ok() &&
               conflict_status.error_code() == grpc::StatusCode::ABORTED,
           "CreateAuditCheckpoint idempotency rejects changed request content");
  }

  {
    auto teacher = make_stub("teacher-1", "teacher", {"content:read"});
    expect(teacher.has_value(), "teacher stub created");
    if (teacher.has_value()) {
      cms::v1::AppendAuditEntryRequest teacher_req;
      teacher_req.set_idempotency_key("grpc-audit-teacher-1");
      teacher_req.set_source_service("cms-gateway");
      teacher_req.mutable_actor()->set_kind(cms::v1::ACTOR_KIND_TEACHER);
      teacher_req.mutable_actor()->set_id("teacher-1");
      teacher_req.set_action("classroom.view");
      teacher_req.set_target_kind("assignment");
      teacher_req.set_target_id("asg-1");
      teacher_req.set_outcome(cms::v1::AUDIT_OUTCOME_ALLOWED);
      teacher_req.set_metadata_json("{}");
      teacher_req.set_request_id("req-teacher-1");
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::AppendAuditEntryResponse resp;
      auto status = teacher->stub->AppendAuditEntry(&ctx, teacher_req, &resp);
      expect(status.ok() && resp.seq() > 0 && resp.entry_hash_hex().size() == 64,
             "AppendAuditEntry accepts teacher actor matching verified assertion");
    }
  }

  {
    grpc::ClientContext ctx;
    set_deadline(ctx);
    cms::v1::GetServiceHealthRequest health_req;
    cms::v1::GetServiceHealthResponse health_resp;
    auto status = admin->stub->GetServiceHealth(&ctx, health_req, &health_resp);
    expect(status.ok() && health_resp.services_size() == 1 &&
               health_resp.services(0).service_name() == "control" &&
               health_resp.services(0).healthy() &&
               health_resp.services(0).checked_at().seconds() > 0,
           "GetServiceHealth returns control self-health");
  }

  {
    auto no_write = make_stub("admin-readonly", "admin", {"settings:read", "audit:read"});
    expect(no_write.has_value(), "read-only admin stub created");
    if (no_write.has_value()) {
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::PlanConfigResponse resp;
      auto status = no_write->stub->PlanConfig(&ctx, plan_req, &resp);
      expect(!status.ok() && status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "PlanConfig requires settings:write capability");
      grpc::ClientContext diff_ctx;
      set_deadline(diff_ctx);
      cms::v1::DiffConfigRequest diff_req;
      diff_req.set_from_version(initial->version);
      diff_req.set_to_version(active_version);
      cms::v1::DiffConfigResponse diff_resp;
      auto diff_status = no_write->stub->DiffConfig(&diff_ctx, diff_req, &diff_resp);
      expect(!diff_status.ok() &&
                 diff_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "DiffConfig requires settings:write capability");
      grpc::ClientContext snapshot_ctx;
      set_deadline(snapshot_ctx);
      cms::v1::GetActiveSnapshotRequest snapshot_req;
      snapshot_req.set_known_version(0);
      cms::v1::GetActiveSnapshotResponse snapshot_resp;
      auto snapshot_status =
          no_write->stub->GetActiveSnapshot(&snapshot_ctx, snapshot_req, &snapshot_resp);
      expect(snapshot_status.ok(),
             "GetActiveSnapshot admits admin holding settings:read");
      grpc::ClientContext list_ctx;
      set_deadline(list_ctx);
      cms::v1::ListAuditEntriesRequest list_req;
      cms::v1::ListAuditEntriesResponse list_resp;
      auto list_status = no_write->stub->ListAuditEntries(&list_ctx, list_req, &list_resp);
      expect(list_status.ok(), "ListAuditEntries admits admin with audit:read");
    }
    auto no_audit = make_stub("admin-noaudit", "admin", {"settings:read"});
    if (no_audit.has_value()) {
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::ListAuditEntriesRequest req;
      cms::v1::ListAuditEntriesResponse resp;
      auto status = no_audit->stub->ListAuditEntries(&ctx, req, &resp);
      expect(!status.ok() && status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "ListAuditEntries requires audit:read");
      grpc::ClientContext verify_ctx;
      set_deadline(verify_ctx);
      cms::v1::VerifyAuditChainRequest verify_req;
      cms::v1::VerifyAuditChainResponse verify_resp;
      auto verify_status = no_audit->stub->VerifyAuditChain(&verify_ctx, verify_req, &verify_resp);
      expect(!verify_status.ok() &&
                 verify_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "VerifyAuditChain requires audit:read");
    }
    auto learner = make_stub("learner-1", "learner", admin_caps);
    if (learner.has_value()) {
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::PlanConfigResponse resp;
      auto status = learner->stub->PlanConfig(&ctx, plan_req, &resp);
      expect(!status.ok() && status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "PlanConfig denies learner actor");
      grpc::ClientContext diff_ctx;
      set_deadline(diff_ctx);
      cms::v1::DiffConfigRequest diff_req;
      diff_req.set_from_version(initial->version);
      diff_req.set_to_version(active_version);
      cms::v1::DiffConfigResponse diff_resp;
      auto diff_status = learner->stub->DiffConfig(&diff_ctx, diff_req, &diff_resp);
      expect(!diff_status.ok() &&
                 diff_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "DiffConfig denies learner actor");
      grpc::ClientContext snapshot_ctx;
      set_deadline(snapshot_ctx);
      cms::v1::GetActiveSnapshotRequest snapshot_req;
      cms::v1::GetActiveSnapshotResponse snapshot_resp;
      auto snapshot_status =
          learner->stub->GetActiveSnapshot(&snapshot_ctx, snapshot_req, &snapshot_resp);
      expect(!snapshot_status.ok() &&
                 snapshot_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "GetActiveSnapshot denies learner actor");

      grpc::ClientContext bad_ctx;
      set_deadline(bad_ctx);
      cms::v1::AppendAuditEntryRequest append_req;
      append_req.set_source_service("cms-gateway");
      append_req.mutable_actor()->set_kind(cms::v1::ACTOR_KIND_ADMIN);
      append_req.mutable_actor()->set_id("admin-1");
      append_req.set_action("config.apply");
      append_req.set_target_kind("config_version");
      append_req.set_target_id("1");
      append_req.set_outcome(cms::v1::AUDIT_OUTCOME_UNSPECIFIED);
      cms::v1::AppendAuditEntryResponse append_resp;
      auto append_status = admin->stub->AppendAuditEntry(&bad_ctx, append_req, &append_resp);
      expect(!append_status.ok() &&
                 append_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
             "AppendAuditEntry requires an explicit outcome");
    }
    auto service_reader = make_stub("svc-reader", "service", {"content:read"});
    expect(service_reader.has_value(), "service reader stub created");
    if (service_reader.has_value()) {
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::GetActiveSnapshotRequest req;
      req.set_known_version(0);
      cms::v1::GetActiveSnapshotResponse resp;
      auto status = service_reader->stub->GetActiveSnapshot(&ctx, req, &resp);
      expect(status.ok(), "GetActiveSnapshot admits authenticated service actor");
    }

    auto wrong_san = make_stub("admin-1", "admin", admin_caps, "cms-bank");
    if (wrong_san.has_value()) {
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::GetActiveSnapshotRequest req;
      cms::v1::GetActiveSnapshotResponse resp;
      auto status = wrong_san->stub->GetActiveSnapshot(&ctx, req, &resp);
      expect(!status.ok() && status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "assertion peer_san mismatch is rejected");
    }
    auto channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
        .target = "127.0.0.1:" + std::to_string(port),
        .mtls = client_tls,
        .expected_peer_san = "cms-control",
        .target_service = "control",
        .assertion_provider = nullptr,
        .default_call = {},
    });
    expect(channel.has_value(), "channel without assertion provider created");
    if (channel.has_value()) {
      auto stub = cms::v1::ControlService::NewStub(*channel);
      grpc::ClientContext ctx;
      set_deadline(ctx);
      cms::v1::GetActiveSnapshotRequest req;
      cms::v1::GetActiveSnapshotResponse resp;
      auto status = stub->GetActiveSnapshot(&ctx, req, &resp);
      expect(!status.ok(), "missing x-cms-assertion metadata is rejected");
    }
  }

  {
    std::shared_ptr<cms::db::PgPool> null_audit_pool;
    cms::control::AuditLedger broken_audit_ledger{null_audit_pool, *app_pool};
    cms::control::ControlServiceImpl broken_service{
        config_store,
        secret_store,
        broken_audit_ledger,
        *ring_dual,
        *checkpoint_key,
        "audit-cp-test",
        []() -> std::vector<cms::control::ServiceHealthEntry> {
          return {cms::control::ServiceHealthEntry{
              .service_name = "control", .healthy = true, .detail = "ok"}};
        }};
    cms::rpc::RpcServerConfig broken_config = server_config;
    broken_config.listen_addr = "127.0.0.1:0";
    cms::rpc::RpcServer broken_server{broken_config};
    broken_server.register_service(&broken_service);
    auto broken_running = broken_server.start();
    expect(broken_running.has_value(), "broken-audit server started");
    if (broken_running.has_value()) {
      auto broken_token = mint_assertion_for(*auth_key, "admin-1", "admin", admin_caps,
                                             "cms-gateway", jti_counter++);
      if (broken_token.has_value()) {
        auto broken_client = make_client(client_tls, broken_server.bound_port(), *broken_token);
        expect(broken_client.has_value(), "broken-audit client created");
        if (broken_client.has_value()) {
          cms::v1::PlanConfigRequest failing_req;
          failing_req.set_idempotency_key("grpc-plan-audit-failure");
          failing_req.set_desired_config_json(
              R"({"api.maintenance_mode":true,"api.rate_limit_rpm":300,"site.default_locale":"en"})");
          failing_req.set_summary("audit failure test");
          grpc::ClientContext ctx;
          set_deadline(ctx);
          cms::v1::PlanConfigResponse resp;
          auto status =
              broken_client->stub->PlanConfig(&ctx, failing_req, &resp);
          expect(!status.ok() &&
                     status.error_code() == grpc::StatusCode::UNAVAILABLE,
                 "PlanConfig fails when audit append fails");

          cms::v1::PlanConfigRequest invalid_req;
          invalid_req.set_idempotency_key("grpc-plan-audit-failure-invalid");
          invalid_req.set_desired_config_json(R"({"api.rate_limit_rpm":5})");
          invalid_req.set_summary("audit failure validation test");
          grpc::ClientContext invalid_ctx;
          set_deadline(invalid_ctx);
          cms::v1::PlanConfigResponse invalid_resp;
          auto invalid_status = broken_client->stub->PlanConfig(&invalid_ctx, invalid_req,
                                                                 &invalid_resp);
          expect(!invalid_status.ok() &&
                     invalid_status.error_code() == grpc::StatusCode::UNAVAILABLE,
                 "PlanConfig validation path fails when audit append fails");

          grpc::ClientContext recover_ctx;
          set_deadline(recover_ctx);
          cms::v1::PlanConfigResponse recover_resp;
          auto recover_status = admin->stub->PlanConfig(&recover_ctx, failing_req, &recover_resp);
          expect(recover_status.ok() && !recover_resp.plan_id().empty(),
                 "idempotent retry on healthy audit records the committed plan");
          if (recover_status.ok() && !recover_resp.plan_id().empty()) {
            auto conn = (*app_pool)->acquire();
            if (conn.has_value()) {
              const std::array<cms::db::PgParam, 1> params{
                  cms::db::PgParam::text(recover_resp.plan_id())};
              auto count = conn->exec_params(
                  "SELECT count(*)::text FROM audit.audit_log"
                  " WHERE action = 'config.plan' AND target_id = $1",
                  params);
              expect(count.has_value() && count->text(0, 0) == "1",
                     "audit failure retry persists exactly one config.plan entry");
            }
          }
        }
      }
      (*broken_running)->Shutdown(std::chrono::system_clock::now() +
                                  std::chrono::seconds(2));
    }
  }

  (*running)->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(2));
}
}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "FAIL: sodium_init failed\n";
    return 1;
  }
  run_dsn_tests();
  run_key_decode_tests();
  run_key_file_tests();
  run_service_config_tests();
  run_time_tests();

  const char* app_dsn = std::getenv("CMS_WAVE7_CONTROL_APP_DSN");
  const char* audit_dsn = std::getenv("CMS_WAVE7_CONTROL_AUDIT_DSN");
  if (app_dsn != nullptr && app_dsn[0] != '\0' && audit_dsn != nullptr &&
      audit_dsn[0] != '\0') {
    run_live_grpc_tests(app_dsn, audit_dsn);
  } else {
    std::cout << "control_service_test: live gRPC tests skipped (DSNs not set)\n";
  }

  if (g_failures > 0) {
    std::cerr << "control_service_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "control_service_test: PASS\n";
  return 0;
}
