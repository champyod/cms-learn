#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <grpcpp/generic/generic_stub.h>
#include <grpcpp/grpcpp.h>
#include <sodium.h>

#include <cms/crypto/paseto.hpp>
#include <cms/error.hpp>
#include <cms/obs/observability.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/endpoint.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/rpc/server.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view label, int line) {
  if (!condition) {
    std::cerr << "FAIL [line " << line << "]: " << label << '\n';
    ++g_failures;
  }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

using Key32 = std::array<std::uint8_t, cms::crypto::ED25519_PUBLIC_KEY_BYTES>;

auto public_key_array(const cms::crypto::Ed25519Keypair& keypair) -> Key32 {
  Key32 out{};
  const auto span = keypair.public_key();
  std::copy(span.begin(), span.end(), out.begin());
  return out;
}

auto base64url(std::span<const std::uint8_t> bytes) -> std::string {
  const auto max_len = sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
  std::string out(max_len, '\0');
  const auto* written = sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(),
                                          sodium_base64_VARIANT_URLSAFE_NO_PADDING);
  out.resize(std::string_view{written == nullptr ? "" : written}.size());
  return out;
}

auto run(const std::string& command) -> bool { return std::system(command.c_str()) == 0; }

struct CertFixtures {
  std::filesystem::path dir;
  bool ok{false};

  ~CertFixtures() {
    std::error_code ec;
    if (!dir.empty()) {
      std::filesystem::remove_all(dir, ec);
    }
  }

  auto generate() -> bool {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_rpc_test_" + std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return false;
    }
    if (!run("openssl genrsa -out " + (dir / "ca.key").string() + " 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run("openssl req -x509 -new -key " + (dir / "ca.key").string() + " -out " +
             (dir / "ca.crt").string() + " -days 2 -subj \"/CN=cms-test-ca\" >/dev/null 2>&1")) {
      return false;
    }
    if (!run("openssl genrsa -out " + (dir / "rogue_ca.key").string() + " 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run("openssl req -x509 -new -key " + (dir / "rogue_ca.key").string() + " -out " +
             (dir / "rogue_ca.crt").string() +
             " -days 2 -subj \"/CN=cms-test-rogue-ca\" >/dev/null 2>&1")) {
      return false;
    }
    ok = issue("srv", "cms-auth", "ca") && issue("gw", "cms-gateway", "ca") &&
         issue("ctrl", "cms-control", "ca") && issue("rogue", "cms-gateway", "rogue_ca");
    return ok;
  }

  auto issue(const std::string& name, const std::string& san, const std::string& ca) -> bool {
    const auto prefix = (dir / name).string();
    if (!run("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run("openssl req -new -key " + prefix + ".key -out " + prefix + ".csr -subj \"/CN=" + san +
             "\" >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "subjectAltName=DNS:" << san << "\nbasicConstraints=CA:FALSE\n";
    }
    return run("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / (ca + ".crt")).string() +
               " -CAkey " + (dir / (ca + ".key")).string() + " -CAcreateserial -out " + prefix +
               ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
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

class TestAuthService final : public cms::v1::AuthService::Service {
 public:
  TestAuthService() {
    auto generated = cms::crypto::Ed25519Keypair::generate();
    if (generated) {
      keypair_ = std::make_unique<cms::crypto::Ed25519Keypair>(std::move(*generated));
    }
    has_keypair_ = generated.has_value();
  }

  auto keypair() const -> const cms::crypto::Ed25519Keypair& { return *keypair_; }
  auto has_keypair() const -> bool { return has_keypair_; }

  grpc::Status VerifyBrowserSession(grpc::ServerContext* /*context*/,
                                    const cms::v1::VerifyBrowserSessionRequest* /*request*/,
                                    cms::v1::VerifyBrowserSessionResponse* response) override {
    handler_entries.fetch_add(1);
    if (fail_verify.load()) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "verify failed");
    }
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_call_ = *call;
      has_call_ = true;
      verified_calls_ += 1;
    }
    response->set_valid(true);
    return grpc::Status::OK;
  }

  grpc::Status GetJwks(grpc::ServerContext* /*context*/,
                       const cms::v1::GetJwksRequest* /*request*/,
                       cms::v1::GetJwksResponse* response) override {
    jwks_calls.fetch_add(1);
    if (stall_jwks.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (fail_jwks.load()) {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED,
                          "upstream-jwks-secret-detail");
    }
    if (!has_keypair_) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "missing keypair");
    }
    const auto& pub = keypair_->public_key();
    response->set_jwks_json("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"" +
                            base64url(pub) + "\"}]}");
    response->set_active_kid("k1");
    return grpc::Status::OK;
  }

  grpc::Status MintServiceAssertion(grpc::ServerContext* /*context*/,
                                    const cms::v1::MintServiceAssertionRequest* request,
                                    cms::v1::MintServiceAssertionResponse* response) override {
    mint_calls.fetch_add(1);
    if (stall_mint.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (fail_mint.load()) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "upstream-mint-secret-detail");
    }
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (!has_keypair_) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "missing keypair");
    }
    if (!call->peer_san.starts_with("cms-")) {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "bad caller SAN");
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_mint_session_id_ = request->session_id();
      last_mint_credential_id_ = request->credential_id();
    }
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    cms::crypto::AssertionClaims claims;
    claims.iss = "cms-auth";
    claims.aud = request->target_service();
    claims.sub = request->subject().id();
    switch (request->subject().kind()) {
      case cms::v1::ACTOR_KIND_ADMIN:
        claims.actor_kind = "admin";
        break;
      case cms::v1::ACTOR_KIND_TEACHER:
        claims.actor_kind = "teacher";
        break;
      case cms::v1::ACTOR_KIND_SERVICE:
        claims.actor_kind = "service";
        break;
      default:
        claims.actor_kind = "learner";
        break;
    }
    claims.iat = now;
    claims.exp = now + (request->ttl_seconds() == 0 ? 60 : request->ttl_seconds());
    claims.jti = "mint-1";
    claims.peer_san = call->peer_san;
    claims.kid = "k1";
    if (request->subject().capabilities_size() > 0) {
      claims.caps.push_back("content:read");
    }
    auto token = cms::crypto::mint_assertion(*keypair_, claims);
    if (!token) {
      return cms::rpc::to_grpc_status(token.error());
    }
    response->set_paseto_assertion(*token);
    response->mutable_expires_at()->set_seconds(claims.exp);
    return grpc::Status::OK;
  }

  auto last_call() -> std::optional<cms::rpc::VerifiedCall> {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_call_) {
      return std::nullopt;
    }
    return last_call_;
  }

  auto verified_calls() -> int {
    std::lock_guard<std::mutex> lock(mutex_);
    return verified_calls_;
  }

  auto last_mint_session_id() -> std::string {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_mint_session_id_;
  }

  auto last_mint_credential_id() -> std::string {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_mint_credential_id_;
  }

  std::atomic<bool> stall_jwks{false};
  std::atomic<bool> stall_mint{false};
  std::atomic<bool> fail_jwks{false};
  std::atomic<bool> fail_mint{false};
  std::atomic<bool> fail_verify{false};
  std::atomic<int> jwks_calls{0};
  std::atomic<int> mint_calls{0};
  std::atomic<int> handler_entries{0};

 private:
  std::unique_ptr<cms::crypto::Ed25519Keypair> keypair_;
  bool has_keypair_{false};
  std::mutex mutex_;
  cms::rpc::VerifiedCall last_call_;
  bool has_call_{false};
  int verified_calls_{0};
  std::string last_mint_session_id_;
  std::string last_mint_credential_id_;
};

auto mint_token(const cms::crypto::Ed25519Keypair& keypair, const std::string& kid,
                const std::string& aud, const std::string& peer_san, std::int64_t iat,
                std::int64_t exp) -> std::string {
  cms::crypto::AssertionClaims claims;
  claims.iss = "cms-auth";
  claims.aud = aud;
  claims.sub = "01950000-0000-7000-8000-000000000001";
  claims.actor_kind = "learner";
  claims.caps = {"content:read"};
  claims.iat = iat;
  claims.exp = exp;
  claims.jti = "j-1";
  claims.peer_san = peer_san;
  claims.kid = kid;
  auto token = cms::crypto::mint_assertion(keypair, claims);
  return token.value_or(std::string{});
}

auto call_verify(const std::shared_ptr<grpc::Channel>& channel,
                 const std::string& token,
                 const std::string& request_id = "req-1",
                 const std::string& traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01")
    -> grpc::Status {
  auto stub = cms::v1::AuthService::NewStub(channel);
  grpc::ClientContext context;
  cms::v1::VerifyBrowserSessionRequest request;
  cms::v1::VerifyBrowserSessionResponse response;
  if (!token.empty() || !request_id.empty() || !traceparent.empty()) {
    if (!token.empty()) {
      context.AddMetadata("x-cms-assertion", token);
    }
    if (!request_id.empty()) {
      context.AddMetadata("x-request-id", request_id);
    }
    if (!traceparent.empty()) {
      context.AddMetadata("traceparent", traceparent);
    }
  }
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
  return stub->VerifyBrowserSession(&context, request, &response);
}

auto call_get_jwks(const std::shared_ptr<grpc::Channel>& channel) -> grpc::Status {
  auto stub = cms::v1::AuthService::NewStub(channel);
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
  cms::v1::GetJwksRequest request;
  cms::v1::GetJwksResponse response;
  return stub->GetJwks(&context, request, &response);
}

auto call_verify_with_provider(const std::shared_ptr<grpc::Channel>& channel, cms::rpc::AssertionProvider& provider,
                               const cms::rpc::OutgoingCallOptions& options) -> grpc::Status {
  auto stub = cms::v1::AuthService::NewStub(channel);
  grpc::ClientContext context;
  auto stamped = cms::rpc::stamp_outgoing_metadata(context, provider, options);
  if (!stamped) {
    return cms::rpc::to_grpc_status(stamped.error());
  }
  cms::v1::VerifyBrowserSessionRequest request;
  cms::v1::VerifyBrowserSessionResponse response;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
  return stub->VerifyBrowserSession(&context, request, &response);
}

auto call_health(const std::shared_ptr<grpc::Channel>& channel, const std::string& service)
    -> std::optional<int> {
  std::string payload;
  payload.push_back('\x0a');
  payload.push_back(static_cast<char>(service.size()));
  payload.append(service);
  grpc::Slice request_slice(payload.data(), payload.size());
  grpc::ByteBuffer request_buffer(&request_slice, 1);
  grpc::GenericStub stub(channel);
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
  grpc::ByteBuffer response_buffer;
  grpc::Status status;
  grpc::CompletionQueue cq;
  auto reader = stub.PrepareUnaryCall(&context, "/grpc.health.v1.Health/Check", request_buffer, &cq);
  reader->StartCall();
  reader->Finish(&response_buffer, &status, nullptr);
  void* tag = nullptr;
  bool ok = false;
  if (!cq.Next(&tag, &ok) || !ok || !status.ok()) {
    return std::nullopt;
  }
  std::vector<grpc::Slice> slices;
  if (!response_buffer.Dump(&slices).ok()) {
    return std::nullopt;
  }
  std::string raw;
  for (const auto& slice : slices) {
    raw.append(reinterpret_cast<const char*>(slice.begin()), slice.size());
  }
  if (raw.size() < 2 || raw[0] != '\x08') {
    return std::nullopt;
  }
  return static_cast<int>(static_cast<unsigned char>(raw[1]));
}

void test_config() {
  std::map<std::string, std::string> env{
      {"CMS_SERVICE", "bank"},
      {"CMS_GRPC_LISTEN_ADDR", "0.0.0.0:8443"},
      {"DATABASE_URL", "postgresql://cms_bank_app@db/cms_bank"},
      {"CMS_RPC_UPSTREAM_DEADLINE_MS", "2000"},
  };
  cms::rpc::EnvLookup lookup = [&env](std::string_view key) -> std::optional<std::string> {
    const auto it = env.find(std::string(key));
    return it == env.end() ? std::nullopt : std::optional<std::string>{it->second};
  };
  cms::rpc::RuntimeConfigLoadOptions options;
  options.require_database_url = true;
  auto config = cms::rpc::load_runtime_config_from_env(lookup, options);
  CHECK(config.has_value());
  if (config) {
    CHECK(config->mtls_cert_file == "/var/lib/cms-learn/tls/tls.crt");
    CHECK(config->mtls_key_file == "/var/lib/cms-learn/tls/tls.key");
    CHECK(config->mtls_ca_file == "/var/lib/cms-learn/tls/ca.crt");
    CHECK(config->mtls_identity == "cms-bank");
    CHECK(config->assertion_issuer == "cms-auth");
    CHECK(config->listen_addr == "0.0.0.0:8443");
    CHECK(config->upstream_rpc_deadline_ms == 2000);
  }
  auto pool = cms::rpc::make_pg_pool_config("postgresql://cms_bank_app@db/cms_bank", 20, "cms-bank");
  CHECK(pool.has_value());
  if (pool) {
    CHECK(pool->max_connections == 20);
    CHECK(pool->dsn.find("postgresql://") == 0);
  }
  CHECK(!cms::rpc::make_pg_pool_config("", 20, "cms-bank").has_value());
  if (config) {
    CHECK(!cms::rpc::load_pg_pool_config(*config, true, 4, "cms-control-audit").has_value());
    CHECK(!cms::rpc::service_endpoint(*config, "auth").has_value());
    CHECK(!cms::rpc::service_endpoint(*config, "unknown").has_value());
  }

  env.clear();
  env["CMS_GRPC_LISTEN_ADDR"] = "localhost";
  env["CMS_MTLS_IDENTITY"] = "wrong";
  auto bad = cms::rpc::load_runtime_config_from_env(lookup, options);
  CHECK(!bad.has_value());
  if (!bad) {
    CHECK(bad.error().message.find("CMS_SERVICE") != std::string::npos);
    CHECK(bad.error().message.find("CMS_GRPC_LISTEN_ADDR") != std::string::npos);
    CHECK(bad.error().message.find("CMS_MTLS_IDENTITY") != std::string::npos);
    CHECK(bad.error().message.find("DATABASE_URL") != std::string::npos);
  }

  CHECK(cms::rpc::validate_listen_address("0.0.0.0:8443").has_value());
  CHECK(cms::rpc::validate_listen_address("127.0.0.1:0").has_value());
  CHECK(cms::rpc::validate_listen_address("[::]:8443").has_value());
  CHECK(!cms::rpc::validate_listen_address("localhost").has_value());
  CHECK(!cms::rpc::validate_listen_address(":8443").has_value());
  CHECK(!cms::rpc::validate_listen_address("host:99999").has_value());
  CHECK(!cms::rpc::validate_listen_address("host:abc").has_value());
  CHECK(!cms::rpc::validate_listen_address("bad host:8443").has_value());

  // D-2 sync server options: defaults 2/2/8, env overrides, explicit overrides, invalid rejected.
  env.clear();
  auto sync_default = cms::rpc::resolve_sync_server_options({}, lookup);
  CHECK(sync_default.has_value());
  if (sync_default) {
    CHECK(sync_default->num_cqs == 2);
    CHECK(sync_default->min_pollers == 2);
    CHECK(sync_default->max_pollers == 8);
  }
  env["CMS_RPC_NUM_CQS"] = "4";
  env["CMS_RPC_MIN_POLLERS"] = "3";
  env["CMS_RPC_MAX_POLLERS"] = "12";
  auto sync_env = cms::rpc::resolve_sync_server_options({}, lookup);
  CHECK(sync_env.has_value());
  if (sync_env) {
    CHECK(sync_env->num_cqs == 4 && sync_env->min_pollers == 3 && sync_env->max_pollers == 12);
  }
  auto sync_explicit = cms::rpc::resolve_sync_server_options(
      cms::rpc::SyncServerOptions{.num_cqs = 6, .min_pollers = 0, .max_pollers = 0}, lookup);
  CHECK(sync_explicit.has_value());
  if (sync_explicit) {
    CHECK(sync_explicit->num_cqs == 6 && sync_explicit->min_pollers == 3 &&
          sync_explicit->max_pollers == 12);
  }
  env["CMS_RPC_NUM_CQS"] = "1";
  auto bad_sync = cms::rpc::resolve_sync_server_options({}, lookup);
  CHECK(!bad_sync.has_value());
  if (!bad_sync) {
    CHECK(bad_sync.error().message.find("CMS_RPC_NUM_CQS") != std::string::npos);
  }
  env["CMS_RPC_NUM_CQS"] = "2";
  env["CMS_RPC_MIN_POLLERS"] = "9";
  env["CMS_RPC_MAX_POLLERS"] = "8";
  auto bad_ratio = cms::rpc::resolve_sync_server_options({}, lookup);
  CHECK(!bad_ratio.has_value());
  if (!bad_ratio) {
    CHECK(bad_ratio.error().message.find("CMS_RPC_MAX_POLLERS") != std::string::npos);
  }
  env["CMS_RPC_MIN_POLLERS"] = "abc";
  CHECK(!cms::rpc::resolve_sync_server_options({}, lookup).has_value());

  // E-1 upstream deadline env.
  env.clear();
  auto default_deadline = cms::rpc::parse_upstream_rpc_deadline_ms(lookup);
  CHECK(default_deadline.has_value() && *default_deadline == 5000);
  env["CMS_RPC_UPSTREAM_DEADLINE_MS"] = "1500";
  auto set_deadline = cms::rpc::parse_upstream_rpc_deadline_ms(lookup);
  CHECK(set_deadline.has_value() && *set_deadline == 1500);
  env["CMS_RPC_UPSTREAM_DEADLINE_MS"] = "50";
  CHECK(!cms::rpc::parse_upstream_rpc_deadline_ms(lookup).has_value());
  env["CMS_RPC_UPSTREAM_DEADLINE_MS"] = "not-a-number";
  CHECK(!cms::rpc::parse_upstream_rpc_deadline_ms(lookup).has_value());

  // B-4 reflection defaults off and is env-gated.
  env.clear();
  auto reflection_default = cms::rpc::resolve_reflection_enabled(false, lookup);
  CHECK(reflection_default.has_value() && !*reflection_default);
  auto reflection_configured = cms::rpc::resolve_reflection_enabled(true, lookup);
  CHECK(reflection_configured.has_value() && *reflection_configured);
  env["CMS_RPC_ENABLE_REFLECTION"] = "0";
  auto reflection_off = cms::rpc::resolve_reflection_enabled(true, lookup);
  CHECK(reflection_off.has_value() && !*reflection_off);
  env["CMS_RPC_ENABLE_REFLECTION"] = "1";
  auto reflection_on = cms::rpc::resolve_reflection_enabled(false, lookup);
  CHECK(reflection_on.has_value() && *reflection_on);
  env["CMS_RPC_ENABLE_REFLECTION"] = "maybe";
  CHECK(!cms::rpc::resolve_reflection_enabled(false, lookup).has_value());
  CHECK(!cms::rpc::RpcServerConfig{}.enable_reflection);
  const cms::rpc::IncomingAssertionPolicy default_policy;
  CHECK(default_policy.allowed_peer_sans.empty());
  CHECK(cms::rpc::RpcServerConfig{}.allowed_peer_sans.empty());
  CHECK(cms::rpc::peer_san_for_service("bank") == "cms-bank");
  CHECK(cms::rpc::service_from_peer_san("cms-bank").has_value());
  CHECK(!cms::rpc::service_from_peer_san("bank").has_value());
}

void test_endpoint_target() {
  const auto https = cms::rpc::endpoint_to_target("https://bank:8443");
  CHECK(https.has_value() && *https == "bank:8443");
  const auto trailing_slash = cms::rpc::endpoint_to_target("https://bank:8443/");
  CHECK(trailing_slash.has_value() && *trailing_slash == "bank:8443");
  const auto http = cms::rpc::endpoint_to_target("http://bank:8443");
  CHECK(http.has_value() && *http == "bank:8443");
  const auto http_trailing_slash = cms::rpc::endpoint_to_target("http://bank:8443/");
  CHECK(http_trailing_slash.has_value() && *http_trailing_slash == "bank:8443");
  const auto host_only = cms::rpc::endpoint_to_target("https://bank");
  CHECK(host_only.has_value() && *host_only == "bank");
  const auto bare_host_port = cms::rpc::endpoint_to_target("bank:8443");
  CHECK(bare_host_port.has_value() && *bare_host_port == "bank:8443");
  const auto bare_host = cms::rpc::endpoint_to_target("bank");
  CHECK(bare_host.has_value() && *bare_host == "bank");

  const auto bad_scheme = cms::rpc::endpoint_to_target("ftp://bank:21");
  CHECK(!bad_scheme.has_value());
  if (!bad_scheme) {
    CHECK(bad_scheme.error().message.find("scheme") != std::string::npos);
  }
  const auto bad_userinfo = cms::rpc::endpoint_to_target("https://user:secret@bank:8443");
  CHECK(!bad_userinfo.has_value());
  if (!bad_userinfo) {
    CHECK(bad_userinfo.error().message.find("secret") == std::string::npos);
  }
  CHECK(!cms::rpc::endpoint_to_target("").has_value());
  CHECK(!cms::rpc::endpoint_to_target(" https://bank:8443").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://bank:8443 ").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://bank:8443\n").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://bank:8443\t").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://bank:8443\x7f").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://bank:8443/health").has_value());
  CHECK(!cms::rpc::endpoint_to_target("https://").has_value());
}

void test_status_mapping() {
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::invalid_argument, "x")).error_code() ==
        grpc::StatusCode::INVALID_ARGUMENT);
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::not_found, "x")).error_code() ==
        grpc::StatusCode::NOT_FOUND);
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::permission_denied, "x")).error_code() ==
        grpc::StatusCode::PERMISSION_DENIED);
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::conflict, "x")).error_code() ==
        grpc::StatusCode::ABORTED);
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::unavailable, "x")).error_code() ==
        grpc::StatusCode::UNAVAILABLE);
  CHECK(cms::rpc::to_grpc_status(cms::Error::make(cms::ErrorCode::internal, "x")).error_code() ==
        grpc::StatusCode::INTERNAL);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "x")).code ==
        cms::ErrorCode::invalid_argument);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::NOT_FOUND, "x")).code ==
        cms::ErrorCode::not_found);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "x")).code ==
        cms::ErrorCode::permission_denied);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::ALREADY_EXISTS, "x")).code ==
        cms::ErrorCode::conflict);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::DEADLINE_EXCEEDED, "x")).code ==
        cms::ErrorCode::unavailable);
  CHECK(cms::rpc::from_grpc_status(grpc::Status(grpc::StatusCode::OK, "x")).code ==
        cms::ErrorCode::internal);
}

void test_jwks_and_keys() {
  auto keypair = cms::crypto::Ed25519Keypair::generate();
  CHECK(keypair.has_value());
  if (!keypair) {
    return;
  }
  const auto jwks = "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"" +
                    base64url(keypair->public_key()) + "\"}]}";
  auto parsed = cms::rpc::parse_jwks_keys(jwks);
  CHECK(parsed.has_value());
  if (parsed) {
    CHECK(parsed->size() == 1);
    CHECK(parsed->at("k1") == public_key_array(*keypair));
  }
  CHECK(!cms::rpc::parse_jwks_keys("{}").has_value());
  CHECK(!cms::rpc::parse_jwks_keys("{\"keys\":[{\"kty\":\"RSA\",\"kid\":\"k1\",\"x\":\"AA\"}]}")
             .has_value());
  cms::rpc::StaticKeySource static_keys;
  static_keys.add_keypair("k1", *keypair);
  CHECK(static_keys.public_key_for("k1").has_value());
  CHECK(!static_keys.public_key_for("unknown").has_value());
}

void test_transport(const CertFixtures& certs) {
  TestAuthService service;
  CHECK(service.has_keypair());
  if (!service.has_keypair()) {
    return;
  }
  auto keys = std::make_shared<cms::rpc::StaticKeySource>();
  keys->add_keypair("k1", service.keypair());
  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = "auth";
  config.mtls = certs.tls("srv", "cms-auth");
  config.key_source = keys;
  config.allowed_peer_sans = {"cms-gateway"};
  cms::rpc::RpcServer server(config);
  server.register_service(&service);
  auto started = server.start();
  CHECK(started.has_value());
  if (!started) {
    std::cerr << "server start failed: " << started.error().message << '\n';
    return;
  }
  auto& running = *started;
  const int port = server.bound_port();
  CHECK(port > 0);
  const std::string target = "127.0.0.1:" + std::to_string(port);
  const auto now = static_cast<std::int64_t>(std::time(nullptr));

  cms::rpc::ChannelConfig channel_config;
  channel_config.target = target;
  channel_config.mtls = certs.tls("gw", "cms-gateway");
  channel_config.expected_peer_san = "cms-auth";
  channel_config.target_service = "auth";
  auto channel = cms::rpc::make_channel(channel_config);
  CHECK(channel.has_value());
  if (channel) {
    const auto valid_token = mint_token(service.keypair(), "k1", "auth", "cms-gateway", now, now + 60);
    CHECK(!valid_token.empty());
    CHECK(call_verify(*channel, valid_token).ok());
    const auto call = service.last_call();
    CHECK(call.has_value());
    if (call) {
      CHECK(call->assertion_verified);
      CHECK(call->peer_san == "cms-gateway");
      CHECK(call->caller_service == "gateway");
      CHECK(call->claims.sub == "01950000-0000-7000-8000-000000000001");
      CHECK(call->request_id == "req-1");
    }

    CHECK(call_verify(*channel, "").error_code() == grpc::StatusCode::PERMISSION_DENIED);
    const auto expired =
        mint_token(service.keypair(), "k1", "auth", "cms-gateway", now - 600, now - 300);
    CHECK(call_verify(*channel, expired).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    const auto wrong_aud = mint_token(service.keypair(), "k1", "bank", "cms-gateway", now, now + 60);
    CHECK(call_verify(*channel, wrong_aud).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    const auto wrong_san =
        mint_token(service.keypair(), "k1", "auth", "cms-control", now, now + 60);
    CHECK(call_verify(*channel, wrong_san).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    const auto unknown_kid =
        mint_token(service.keypair(), "k2", "auth", "cms-gateway", now, now + 60);
    CHECK(call_verify(*channel, unknown_kid).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(call_verify(*channel, valid_token, "", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01")
              .error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(service.handler_entries.load() == 1);

    auto stub = cms::v1::AuthService::NewStub(*channel);
    grpc::ClientContext jwks_context;
    cms::v1::GetJwksRequest jwks_request;
    cms::v1::GetJwksResponse jwks_response;
    jwks_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
    CHECK(stub->GetJwks(&jwks_context, jwks_request, &jwks_response).ok());
    CHECK(jwks_response.active_kid() == "k1");

    auto health = call_health(*channel, "");
    CHECK(health.has_value() && *health == 1);
    auto health_named = call_health(*channel, "auth");
    CHECK(health_named.has_value() && *health_named == 1);

    cms::rpc::AuthAssertionProvider::Options provider_options;
    provider_options.auth_channel = *channel;
    provider_options.ttl_seconds = 60;
    cms::rpc::AuthAssertionProvider provider(provider_options);
    cms::rpc::OutgoingCallOptions outgoing;
    outgoing.target_service = "auth";
    outgoing.subject.sub = "01950000-0000-7000-8000-000000000001";
    outgoing.subject.actor_kind = "learner";
    outgoing.subject.caps = {"content:read"};
    outgoing.subject.session_id = "01950000-0000-7000-8000-0000000000b1";
    outgoing.request_id = "req-provider";
    outgoing.traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
    CHECK(call_verify_with_provider(*channel, provider, outgoing).ok());
    const auto provider_call = service.last_call();
    CHECK(provider_call.has_value());
    if (provider_call) {
      CHECK(provider_call->request_id == "req-provider");
      CHECK(provider_call->claims.sub == outgoing.subject.sub);
      CHECK(provider_call->claims.caps.size() == 1 && provider_call->claims.caps[0] == "content:read");
    }
    CHECK(service.last_mint_session_id() == outgoing.subject.session_id);
    CHECK(service.last_mint_credential_id().empty());

    cms::rpc::OutgoingCallOptions teacher_outgoing = outgoing;
    teacher_outgoing.subject.actor_kind = "teacher";
    teacher_outgoing.request_id = "req-teacher";
    CHECK(call_verify_with_provider(*channel, provider, teacher_outgoing).ok());
    const auto teacher_call = service.last_call();
    CHECK(teacher_call.has_value());
    if (teacher_call) {
      CHECK(teacher_call->claims.actor_kind == "teacher");
      CHECK(teacher_call->claims.sub == teacher_outgoing.subject.sub);
    }

    cms::rpc::OutgoingCallOptions session_two = outgoing;
    session_two.subject.session_id = "01950000-0000-7000-8000-0000000000b2";
    session_two.request_id = "req-session-two";
    const int mint_before_sessions = service.mint_calls.load();
    CHECK(call_verify_with_provider(*channel, provider, session_two).ok());
    CHECK(service.mint_calls.load() == mint_before_sessions + 1);
    CHECK(service.last_mint_session_id() == session_two.subject.session_id);
    CHECK(service.last_mint_credential_id().empty());

    cms::rpc::OutgoingCallOptions credential_outgoing = outgoing;
    credential_outgoing.subject.session_id.clear();
    credential_outgoing.subject.credential_id = "01950000-0000-7000-8000-0000000000c1";
    credential_outgoing.request_id = "req-credential";
    CHECK(call_verify_with_provider(*channel, provider, credential_outgoing).ok());
    CHECK(service.last_mint_session_id().empty());
    CHECK(service.last_mint_credential_id() == credential_outgoing.subject.credential_id);

    cms::rpc::StaticAssertionProvider static_provider(valid_token, now + 60);
    CHECK(call_verify_with_provider(*channel, static_provider, outgoing).ok());
    cms::rpc::StaticAssertionProvider expired_provider(valid_token, now - 1);
    CHECK(call_verify_with_provider(*channel, expired_provider, outgoing).error_code() ==
          grpc::StatusCode::PERMISSION_DENIED);

    cms::rpc::JwksKeySource::Options jwks_options;
    jwks_options.auth_channel = *channel;
    cms::rpc::JwksKeySource jwks_source(jwks_options);
    auto looked_up = jwks_source.public_key_for("k1");
    CHECK(looked_up.has_value());
    if (looked_up) {
      CHECK(*looked_up == public_key_array(service.keypair()));
    }
    CHECK(!jwks_source.public_key_for("missing").has_value());
  }

  cms::rpc::ChannelConfig rogue_config = channel_config;
  rogue_config.mtls = certs.tls("rogue", "cms-gateway");
  auto rogue_channel = cms::rpc::make_channel(rogue_config);
  CHECK(rogue_channel.has_value());
  if (rogue_channel) {
    const auto token = mint_token(service.keypair(), "k1", "auth", "cms-gateway", now, now + 60);
    const auto status = call_verify(*rogue_channel, token);
    CHECK(!status.ok());
    CHECK(status.error_code() == grpc::StatusCode::UNAVAILABLE ||
          status.error_code() == grpc::StatusCode::UNAUTHENTICATED);
  }

  cms::rpc::ChannelConfig control_config = channel_config;
  control_config.mtls = certs.tls("ctrl", "cms-control");
  auto control_channel = cms::rpc::make_channel(control_config);
  CHECK(control_channel.has_value());
  if (control_channel) {
    const auto token = mint_token(service.keypair(), "k1", "auth", "cms-control", now, now + 60);
    CHECK(call_verify(*control_channel, token).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    // B-4: exempt methods still require an allowlisted mTLS peer SAN.
    CHECK(call_get_jwks(*control_channel).error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(!call_health(*control_channel, "").has_value());
  }

  running->Shutdown();
}

void test_stalled_auth(const CertFixtures& certs) {
  TestAuthService service;
  CHECK(service.has_keypair());
  if (!service.has_keypair()) {
    return;
  }
  auto keys = std::make_shared<cms::rpc::StaticKeySource>();
  keys->add_keypair("k1", service.keypair());
  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = "auth";
  config.mtls = certs.tls("srv", "cms-auth");
  config.key_source = keys;
  config.allowed_peer_sans = {"cms-gateway"};
  config.sync_options = cms::rpc::SyncServerOptions{.num_cqs = 4, .min_pollers = 2, .max_pollers = 10};
  cms::rpc::RpcServer server(config);
  server.register_service(&service);
  auto started = server.start();
  CHECK(started.has_value());
  if (!started) {
    std::cerr << "stalled-auth server start failed: " << started.error().message << '\n';
    return;
  }
  CHECK(server.resolved_sync_options().num_cqs == 4);
  CHECK(server.resolved_sync_options().min_pollers == 2);
  CHECK(server.resolved_sync_options().max_pollers == 10);
  const std::string target = "127.0.0.1:" + std::to_string(server.bound_port());

  cms::rpc::ChannelConfig channel_config;
  channel_config.target = target;
  channel_config.mtls = certs.tls("gw", "cms-gateway");
  channel_config.expected_peer_san = "cms-auth";
  channel_config.target_service = "auth";
  auto channel = cms::rpc::make_channel(channel_config);
  CHECK(channel.has_value());
  if (!channel) {
    (*started)->Shutdown();
    return;
  }

  // E-1 JWKS: refresh runs outside the cache lock under a deadline; concurrent cached reads proceed.
  cms::rpc::JwksKeySource::Options jwks_options;
  jwks_options.auth_channel = *channel;
  jwks_options.rpc_deadline = std::chrono::milliseconds{100};
  jwks_options.min_refresh_interval = std::chrono::seconds{0};
  cms::rpc::JwksKeySource jwks(jwks_options);
  CHECK(jwks.public_key_for("k1").has_value());
  service.stall_jwks.store(true);
  const int jwks_before = service.jwks_calls.load();
  cms::Result<Key32> stalled_lookup =
      std::unexpected(cms::Error::make(cms::ErrorCode::internal, "unset"));
  const auto refresh_started = std::chrono::steady_clock::now();
  std::thread refresher([&jwks, &stalled_lookup] {
    stalled_lookup = jwks.public_key_for("missing-kid");
  });
  for (int i = 0; i < 200 && service.jwks_calls.load() == jwks_before; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(service.jwks_calls.load() > jwks_before);
  const auto cached_start = std::chrono::steady_clock::now();
  auto cached_lookup = jwks.public_key_for("k1");
  const auto cached_elapsed = std::chrono::steady_clock::now() - cached_start;
  CHECK(cached_lookup.has_value());
  CHECK(cached_elapsed < std::chrono::milliseconds{50});
  refresher.join();
  const auto refresh_elapsed = std::chrono::steady_clock::now() - refresh_started;
  CHECK(!stalled_lookup.has_value());
  CHECK(refresh_elapsed >= std::chrono::milliseconds{80});
  CHECK(refresh_elapsed < std::chrono::milliseconds{450});
  if (!stalled_lookup) {
    CHECK(stalled_lookup.error().message == "JWKS refresh failed");
  }
  service.stall_jwks.store(false);

  service.fail_jwks.store(true);
  cms::rpc::JwksKeySource failing_jwks(jwks_options);
  auto failed_lookup = failing_jwks.public_key_for("k1");
  CHECK(!failed_lookup.has_value());
  if (!failed_lookup) {
    CHECK(failed_lookup.error().message == "JWKS refresh failed");
    CHECK(failed_lookup.error().message.find("upstream-jwks-secret-detail") == std::string::npos);
  }
  service.fail_jwks.store(false);

  // E-1 mint: deadline applies, cache reads proceed during a stalled mint, upstream text is hidden.
  cms::rpc::AuthAssertionProvider::Options provider_options;
  provider_options.auth_channel = *channel;
  provider_options.ttl_seconds = 60;
  provider_options.rpc_deadline = std::chrono::milliseconds{100};
  cms::rpc::AuthAssertionProvider provider(provider_options);
  cms::rpc::OutgoingCallOptions first;
  first.target_service = "auth";
  first.subject.sub = "01950000-0000-7000-8000-0000000000a1";
  first.subject.actor_kind = "learner";
  first.subject.caps = {"content:read"};
  cms::rpc::OutgoingCallOptions second = first;
  second.subject.sub = "01950000-0000-7000-8000-0000000000a2";
  CHECK(provider.acquire(first).has_value());
  service.stall_mint.store(true);
  const int mint_before = service.mint_calls.load();
  const auto mint_started = std::chrono::steady_clock::now();
  cms::Result<cms::rpc::OutgoingAssertion> stalled_mint =
      std::unexpected(cms::Error::make(cms::ErrorCode::internal, "unset"));
  std::thread minter([&provider, &second, &stalled_mint] {
    stalled_mint = provider.acquire(second);
  });
  for (int i = 0; i < 200 && service.mint_calls.load() == mint_before; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(service.mint_calls.load() > mint_before);
  const auto cached_mint_start = std::chrono::steady_clock::now();
  auto cached_mint = provider.acquire(first);
  const auto cached_mint_elapsed = std::chrono::steady_clock::now() - cached_mint_start;
  CHECK(cached_mint.has_value());
  CHECK(cached_mint_elapsed < std::chrono::milliseconds{50});
  minter.join();
  const auto mint_elapsed = std::chrono::steady_clock::now() - mint_started;
  CHECK(!stalled_mint.has_value());
  CHECK(mint_elapsed >= std::chrono::milliseconds{80});
  CHECK(mint_elapsed < std::chrono::milliseconds{450});
  if (!stalled_mint) {
    CHECK(stalled_mint.error().message == "assertion mint failed");
  }
  service.stall_mint.store(false);

  service.fail_mint.store(true);
  cms::rpc::OutgoingCallOptions third = first;
  third.subject.sub = "01950000-0000-7000-8000-0000000000a3";
  auto failed_mint = provider.acquire(third);
  CHECK(!failed_mint.has_value());
  if (!failed_mint) {
    CHECK(failed_mint.error().message == "assertion mint failed");
    CHECK(failed_mint.error().message.find("upstream-mint-secret-detail") == std::string::npos);
  }
  service.fail_mint.store(false);

  (*started)->Shutdown();
}

void test_rpc_telemetry(const CertFixtures& certs) {
  TestAuthService service;
  CHECK(service.has_keypair());
  if (!service.has_keypair()) {
    return;
  }
  auto keys = std::make_shared<cms::rpc::StaticKeySource>();
  keys->add_keypair("k1", service.keypair());
  cms::obs::OtlpExporterConfig exporter_config;
  exporter_config.endpoint = "http://127.0.0.1:4318/";
  exporter_config.service_name = "auth";
  exporter_config.queue_capacity = 64;
  auto exporter = std::make_shared<cms::obs::OtlpHttpExporter>(exporter_config);
  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = "auth";
  config.mtls = certs.tls("srv", "cms-auth");
  config.key_source = keys;
  config.allowed_peer_sans = {"cms-gateway"};
  config.exporter = exporter;
  cms::rpc::RpcServer server(config);
  server.register_service(&service);
  auto started = server.start();
  CHECK(started.has_value());
  if (!started) {
    return;
  }
  cms::rpc::ChannelConfig channel_config;
  channel_config.target = "127.0.0.1:" + std::to_string(server.bound_port());
  channel_config.mtls = certs.tls("gw", "cms-gateway");
  channel_config.expected_peer_san = "cms-auth";
  channel_config.target_service = "auth";
  auto channel = cms::rpc::make_channel(channel_config);
  CHECK(channel.has_value());
  if (!channel) {
    (*started)->Shutdown();
    return;
  }
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  const auto token = mint_token(service.keypair(), "k1", "auth", "cms-gateway", now, now + 60);
  const std::string traceparent =
      "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
  CHECK(call_verify(*channel, token, "req-otel-ok", traceparent).ok());
  service.fail_verify.store(true);
  const auto failed = call_verify(*channel, token, "req-otel-bad", traceparent);
  service.fail_verify.store(false);
  CHECK(failed.error_code() == grpc::StatusCode::INTERNAL);

  const auto spans = exporter->span_queue().drain(64);
  bool saw_ok = false;
  bool saw_error = false;
  for (const auto& span : spans) {
    if (span.name != "/cms.v1.AuthService/VerifyBrowserSession") {
      continue;
    }
    CHECK(span.trace_id == "4bf92f3577b34da6a3ce929d0e0e4736");
    CHECK(span.start_unix_ns > 0);
    CHECK(span.end_unix_ns >= span.start_unix_ns);
    if (span.ok) {
      saw_ok = true;
    } else {
      saw_error = true;
    }
  }
  CHECK(saw_ok);
  CHECK(saw_error);
  bool saw_metric = false;
  for (const auto& entry : exporter->metrics().snapshot()) {
    if (entry.operation != "/cms.v1.AuthService/VerifyBrowserSession") {
      continue;
    }
    saw_metric = true;
    CHECK(entry.requests >= 2);
    CHECK(entry.errors >= 1);
    CHECK(entry.duration_sum_ms >= 0.0);
  }
  CHECK(saw_metric);
  (*started)->Shutdown();
}

void test_bad_server_config(const CertFixtures& certs) {
  cms::rpc::RpcServerConfig config;
  config.listen_addr = "not-an-address";
  config.service_name = "auth";
  config.mtls = certs.tls("srv", "cms-auth");
  config.key_source = std::make_shared<cms::rpc::StaticKeySource>();
  cms::rpc::RpcServer server(config);
  CHECK(!server.start().has_value());
  config.listen_addr = "127.0.0.1:0";
  config.key_source = nullptr;
  cms::rpc::RpcServer missing_key(config);
  CHECK(!missing_key.start().has_value());
  config.key_source = std::make_shared<cms::rpc::StaticKeySource>();
  config.mtls.cert_path = "/nonexistent/cert.pem";
  cms::rpc::RpcServer missing_cert(config);
  CHECK(!missing_cert.start().has_value());
  config.mtls = certs.tls("srv", "cms-auth");
  config.sync_options = cms::rpc::SyncServerOptions{.num_cqs = 1, .min_pollers = 2, .max_pollers = 8};
  cms::rpc::RpcServer bad_sync(config);
  CHECK(!bad_sync.start().has_value());
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "libsodium init failed\n";
    return 1;
  }
  test_config();
  test_endpoint_target();
  test_status_mapping();
  test_jwks_and_keys();
  CertFixtures certs;
  if (!certs.generate()) {
    std::cerr << "FAIL: openssl certificate fixture generation failed\n";
    return 1;
  }
  test_transport(certs);
  test_stalled_auth(certs);
  test_rpc_telemetry(certs);
  test_bad_server_config(certs);
  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "cms_rpc_tests passed\n";
  return 0;
}
