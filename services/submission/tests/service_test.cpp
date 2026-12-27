#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <unistd.h>

#include <grpcpp/grpcpp.h>
#include <sodium.h>

#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/judge/archive.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/server.hpp>
#include <cms/rpc/status.hpp>
#include <cms/store/garage_keys.hpp>
#include <cms/submission/judge_stream.hpp>
#include <cms/submission/proto_mapping.hpp>
#include <cms/submission/service.hpp>
#include <cms/submission/service_clients.hpp>
#include <cms/submission/submission_store.hpp>
#include <cms/v1/auth.grpc.pb.h>
#include <cms/v1/bank.grpc.pb.h>
#include <cms/v1/classroom.grpc.pb.h>
#include <cms/v1/submission.grpc.pb.h>

namespace {

int g_failures = 0;

void expect(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

constexpr std::string_view TRACEPARENT =
    "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";

auto run_shell(const std::string& command) -> bool {
  return std::system(command.c_str()) == 0;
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

  auto generate() -> bool {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_submission_service_test_" + std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return false;
    }
    if (!run_shell("openssl genrsa -out " + (dir / "ca.key").string() + " 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_shell("openssl req -x509 -new -key " + (dir / "ca.key").string() + " -out " +
                   (dir / "ca.crt").string() +
                   " -days 2 -subj \"/CN=cms-submission-test-ca\" >/dev/null 2>&1")) {
      return false;
    }
    for (const auto& [name, san] : std::vector<std::pair<std::string, std::string>>{
             {"auth", "cms-auth"},
             {"bank", "cms-bank"},
             {"classroom", "cms-classroom"},
             {"submission", "cms-submission"},
             {"gateway", "cms-gateway"}}) {
      if (!issue(name, san)) {
        return false;
      }
    }
    ok = true;
    return true;
  }

  auto issue(const std::string& name, const std::string& san) -> bool {
    const auto prefix = (dir / name).string();
    if (!run_shell("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run_shell("openssl req -new -key " + prefix + ".key -out " + prefix +
                   ".csr -subj \"/CN=" + san + "\" >/dev/null 2>&1")) {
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

auto base64url(std::span<const std::uint8_t> bytes) -> std::string {
  const auto max_len =
      sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
  auto out = std::string(max_len, '\0');
  const auto* written = sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(),
                                          sodium_base64_VARIANT_URLSAFE_NO_PADDING);
  out.resize(std::string_view{written == nullptr ? "" : written}.size());
  return out;
}

auto capability_name(cms::v1::Capability capability) -> std::string {
  switch (capability) {
    case cms::v1::CAPABILITY_CONTENT_READ:
      return "content:read";
    case cms::v1::CAPABILITY_CONTENT_WRITE:
      return "content:write";
    case cms::v1::CAPABILITY_SUBMISSION_READ:
      return "submission:read";
    case cms::v1::CAPABILITY_SUBMISSION_GRADE:
      return "submission:grade";
    case cms::v1::CAPABILITY_CLASSROOM_READ:
      return "classroom:read";
    case cms::v1::CAPABILITY_CLASSROOM_MANAGE:
      return "classroom:manage";
    default:
      return {};
  }
}

auto actor_kind_name(cms::v1::ActorKind kind) -> std::string {
  switch (kind) {
    case cms::v1::ACTOR_KIND_LEARNER:
      return "learner";
    case cms::v1::ACTOR_KIND_ADMIN:
      return "admin";
    case cms::v1::ACTOR_KIND_SERVICE:
      return "service";
    case cms::v1::ACTOR_KIND_TEACHER:
      return "teacher";
    default:
      return {};
  }
}

auto mint_token(const cms::crypto::Ed25519Keypair& keypair, std::string_view aud,
                std::string_view sub, std::string_view actor_kind,
                const std::vector<std::string>& caps, std::string_view peer_san)
    -> std::string {
  auto claims = cms::crypto::AssertionClaims{};
  claims.iss = "cms-auth";
  claims.aud = std::string{aud};
  claims.sub = std::string{sub};
  claims.actor_kind = std::string{actor_kind};
  claims.caps = caps;
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  claims.iat = now;
  claims.exp = now + 60;
  claims.jti = "j-" + std::to_string(now) + "-" + std::string{sub};
  claims.peer_san = std::string{peer_san};
  claims.kid = "k1";
  return cms::crypto::mint_assertion(keypair, claims).value_or(std::string{});
}

class FakeAuthService final : public cms::v1::AuthService::Service {
 public:
  FakeAuthService() {
    auto generated = cms::crypto::Ed25519Keypair::generate();
    if (generated) {
      keypair_ = std::make_unique<cms::crypto::Ed25519Keypair>(std::move(*generated));
    }
  }

  auto keypair() const -> const cms::crypto::Ed25519Keypair& { return *keypair_; }

  grpc::Status GetJwks(grpc::ServerContext*, const cms::v1::GetJwksRequest*,
                       cms::v1::GetJwksResponse* response) override {
    if (keypair_ == nullptr) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "missing keypair");
    }
    const auto& pub = keypair_->public_key();
    response->set_jwks_json(
        "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"" +
        base64url(pub) + "\"}]}");
    response->set_active_kid("k1");
    return grpc::Status::OK;
  }

  grpc::Status MintServiceAssertion(grpc::ServerContext*,
                                    const cms::v1::MintServiceAssertionRequest* request,
                                    cms::v1::MintServiceAssertionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call.has_value()) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (keypair_ == nullptr) {
      return grpc::Status(grpc::StatusCode::INTERNAL, "missing keypair");
    }
    if (call->peer_san != "cms-submission") {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "unexpected assertion caller");
    }
    auto claims = cms::crypto::AssertionClaims{};
    claims.iss = "cms-auth";
    claims.aud = request->target_service();
    claims.sub = request->subject().id();
    claims.actor_kind = actor_kind_name(request->subject().kind());
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    claims.iat = now;
    claims.exp = now + (request->ttl_seconds() == 0 ? 60 : request->ttl_seconds());
    claims.jti = "mint-" + std::to_string(next_jti_++);
    claims.peer_san = call->peer_san;
    claims.kid = "k1";
    for (const auto capability : request->subject().capabilities()) {
      const auto name = capability_name(static_cast<cms::v1::Capability>(capability));
      if (!name.empty()) {
        claims.caps.push_back(name);
      }
    }
    auto token = cms::crypto::mint_assertion(*keypair_, claims);
    if (!token.has_value()) {
      return cms::rpc::to_grpc_status(token.error());
    }
    response->set_paseto_assertion(*token);
    response->mutable_expires_at()->set_seconds(claims.exp);
    return grpc::Status::OK;
  }

 private:
  std::unique_ptr<cms::crypto::Ed25519Keypair> keypair_;
  std::atomic<int> next_jti_{1};
};

struct FakeBankTask {
  std::string archive_bucket{"tasks"};
  std::string archive_key;
  std::string archive_sha256_hex;
  std::int64_t archive_size_bytes{0};
  std::int32_t time_limit_ms{2000};
  std::int32_t memory_used_limit_mb{256};
  std::int32_t memory_reserved_limit_mb{512};
};

class FakeBankService final : public cms::v1::BankService::Service {
 public:
  void set_task(FakeBankTask task) {
    std::lock_guard lock(mutex_);
    task_ = std::move(task);
  }

  grpc::Status GetTask(grpc::ServerContext*, const cms::v1::GetTaskRequest* request,
                       cms::v1::GetTaskResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call.has_value()) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (!call->assertion_verified || call->peer_san != "cms-submission") {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "bank requires cms-submission");
    }
    if (request->ref().task_id().empty() || request->ref().task_version() <= 0) {
      return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "task ref is incomplete");
    }
    auto task = FakeBankTask{};
    {
      std::lock_guard lock(mutex_);
      task = task_;
    }
    auto* detail = response->mutable_task();
    detail->mutable_summary()->set_task_kind(cms::v1::TASK_KIND_BATCH);
    detail->set_checker_kind(cms::v1::CHECKER_KIND_TESTLIB);
    detail->set_time_limit_ms(task.time_limit_ms);
    detail->set_memory_used_limit_mb(task.memory_used_limit_mb);
    detail->set_memory_reserved_limit_mb(task.memory_reserved_limit_mb);
    auto* archive = detail->mutable_archive_ref();
    archive->set_bucket(task.archive_bucket);
    archive->set_key(task.archive_key);
    archive->set_sha256_hex(task.archive_sha256_hex);
    archive->set_size_bytes(task.archive_size_bytes);
    detail->add_allowed_languages(cms::v1::LANGUAGE_ID_CPP17);
    calls_.fetch_add(1);
    return grpc::Status::OK;
  }

  [[nodiscard]] auto calls() const -> int { return calls_.load(); }

 private:
  std::mutex mutex_;
  FakeBankTask task_;
  std::atomic<int> calls_{0};
};

class FakeClassroomService final : public cms::v1::ClassroomService::Service {
 public:
  grpc::Status GetSubmissionEligibility(
      grpc::ServerContext*, const cms::v1::GetSubmissionEligibilityRequest*,
      cms::v1::GetSubmissionEligibilityResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call.has_value()) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (!call->assertion_verified || call->peer_san != "cms-submission") {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED,
                          "classroom requires cms-submission");
    }
    response->set_allowed(true);
    response->set_in_olympiad_window(true);
    response->set_late_policy(cms::v1::LATE_POLICY_KIND_ALLOW_FULL);
    response->set_denial_code("ok");
    calls_.fetch_add(1);
    return grpc::Status::OK;
  }

  [[nodiscard]] auto calls() const -> int { return calls_.load(); }

 private:
  std::atomic<int> calls_{0};
};

class MemorySourceStore final : public cms::submission::SourceObjectStore,
                                public cms::submission::SourceObjectReader {
 public:
  auto put_object(std::string_view bucket, std::string_view key, std::string_view bytes) -> void {
    std::lock_guard lock(mutex_);
    objects_[std::string{bucket} + "/" + std::string{key}] = std::string{bytes};
  }

  auto write_source(std::string_view bucket, std::string_view key, std::string_view bytes,
                    std::string_view sha256_hex) -> cms::Result<void> override {
    if (cms::store::sha256_hex(bytes) != sha256_hex) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument, "digest mismatch"));
    }
    put_object(bucket, key, bytes);
    return {};
  }

  auto read_source(std::string_view bucket, std::string_view key, std::string_view sha256_hex,
                   std::size_t max_bytes) -> cms::Result<std::string> override {
    std::lock_guard lock(mutex_);
    ++read_calls_;
    const auto found = objects_.find(std::string{bucket} + "/" + std::string{key});
    if (found == objects_.end()) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found, "source not found"));
    }
    if (found->second.size() > max_bytes) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::invalid_argument, "object exceeds the size bound"));
    }
    if (cms::store::sha256_hex(found->second) != sha256_hex) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::conflict, "source digest changed"));
    }
    return found->second;
  }

  auto object_size(std::string_view bucket, std::string_view key, std::size_t max_bytes)
      -> cms::Result<std::int64_t> override {
    std::lock_guard lock(mutex_);
    ++size_calls_;
    const auto found = objects_.find(std::string{bucket} + "/" + std::string{key});
    if (found == objects_.end()) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found, "source not found"));
    }
    if (found->second.size() > max_bytes) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::invalid_argument, "object exceeds the size bound"));
    }
    return static_cast<std::int64_t>(found->second.size());
  }

  [[nodiscard]] auto read_calls() const -> int {
    std::lock_guard lock(mutex_);
    return read_calls_;
  }

  [[nodiscard]] auto size_calls() const -> int {
    std::lock_guard lock(mutex_);
    return size_calls_;
  }

  void reset_calls() {
    std::lock_guard lock(mutex_);
    read_calls_ = 0;
    size_calls_ = 0;
  }

 private:
  mutable std::mutex mutex_;
  std::map<std::string, std::string> objects_;
  int read_calls_{0};
  int size_calls_{0};
};

void test_endpoint_target() {
  const auto https = cms::submission::endpoint_to_grpc_target("https://bank:8443");
  expect(https.has_value() && *https == "bank:8443", "https endpoint maps to host:port");
  const auto no_port = cms::submission::endpoint_to_grpc_target("https://bank");
  expect(no_port.has_value() && *no_port == "bank", "endpoint host without port kept");
  const auto http = cms::submission::endpoint_to_grpc_target("http://bank:8443");
  expect(http.has_value() && *http == "bank:8443", "http endpoint maps to host:port");
  const auto trailing_slash = cms::submission::endpoint_to_grpc_target("https://bank:8443/");
  expect(trailing_slash.has_value() && *trailing_slash == "bank:8443",
         "trailing slash is accepted");
  const auto bare = cms::submission::endpoint_to_grpc_target("bank:8443");
  expect(bare.has_value() && *bare == "bank:8443", "bare host:port is accepted");
  expect(!cms::submission::endpoint_to_grpc_target("ftp://bank:21").has_value(),
         "non-http endpoint rejected");
  expect(!cms::submission::endpoint_to_grpc_target("https://user@bank:8443").has_value(),
         "userinfo endpoint rejected");
  expect(!cms::submission::endpoint_to_grpc_target("https://bank:8443\n").has_value(),
         "control byte endpoint rejected");
}

void test_timestamp_mapping() {
  google::protobuf::Timestamp stamp;
  const auto parsed = cms::submission::parse_pg_timestamp("2026-12-24 16:00:00.123456+00", &stamp);
  expect(parsed.has_value(), "pg timestamp parses");
  if (parsed.has_value()) {
    expect(stamp.nanos() == 123456000, "pg timestamp fractional nanos");
  }
  google::protobuf::Timestamp round;
  cms::submission::set_timestamp_ms(&round, 1766592000123);
  expect(round.seconds() == 1766592000 && round.nanos() == 123000000,
         "epoch ms maps to protobuf timestamp");
  expect(!cms::submission::parse_pg_timestamp("not-a-time", &stamp).has_value(),
         "malformed timestamp rejected");
}

void test_proto_enum_mapping() {
  expect(cms::submission::to_wire_language(cms::v1::LANGUAGE_ID_CPP20).has_value(),
         "proto language maps to wire language");
  expect(!cms::submission::to_wire_language(cms::v1::LANGUAGE_ID_UNSPECIFIED).has_value(),
         "unspecified language rejected");
  expect(cms::submission::to_proto_submission_status(cms::submission::SubmissionStatus::queued) ==
             cms::v1::SUBMISSION_STATUS_QUEUED,
         "submission status queued maps");
  expect(cms::submission::to_proto_verdict(cms::judge::wire::Verdict::wrong_answer) ==
             cms::v1::VERDICT_WRONG_ANSWER,
         "verdict maps");
  expect(cms::submission::scope_kind_token(cms::v1::SCORING_SCOPE_KIND_ASSIGNMENT)
             .value_or("") == "assignment",
         "scope kind token maps");
}

void test_archive_size_resolution() {
  using cms::judge::wire::ObjectRef;
  using cms::submission::resolve_task_archive_ref;
  auto reader = MemorySourceStore{};
  const auto archive = std::string{"task-archive-bytes"};
  const auto sha = cms::store::sha256_hex(archive);
  reader.put_object("tasks", "archives/t1.zip", archive);

  auto zero_size = ObjectRef{
      .bucket = "tasks", .key = "archives/t1.zip", .sha256_hex = sha, .size_bytes = 0};
  const auto resolved = resolve_task_archive_ref(zero_size, reader);
  expect(resolved.has_value() &&
             zero_size.size_bytes == static_cast<std::int64_t>(archive.size()),
         "zero archive size is resolved from the object stat");
  expect(reader.size_calls() == 1 && reader.read_calls() == 0,
         "zero archive size stats the object without buffering its body");

  reader.reset_calls();
  auto explicit_size = ObjectRef{
      .bucket = "tasks", .key = "archives/t1.zip", .sha256_hex = sha, .size_bytes = 7};
  expect(resolve_task_archive_ref(explicit_size, reader).has_value() &&
             explicit_size.size_bytes == 7,
         "explicit positive archive size is kept");
  expect(reader.read_calls() == 0 && reader.size_calls() == 0,
         "explicit positive archive size does not contact the object store");

  auto empty_ref = ObjectRef{};
  expect(resolve_task_archive_ref(empty_ref, reader).has_value(),
         "empty archive ref needs no resolution");
  expect(reader.read_calls() == 0 && reader.size_calls() == 0,
         "empty archive ref does not contact the object store");

  auto negative = ObjectRef{
      .bucket = "tasks", .key = "archives/t1.zip", .sha256_hex = sha, .size_bytes = -1};
  const auto negative_result = resolve_task_archive_ref(negative, reader);
  expect(!negative_result.has_value() &&
             negative_result.error().code == cms::ErrorCode::invalid_argument,
         "negative archive size is rejected");

  auto missing = ObjectRef{.bucket = "tasks",
                           .key = "archives/missing.zip",
                           .sha256_hex = sha,
                           .size_bytes = 0};
  const auto missing_result = resolve_task_archive_ref(missing, reader);
  expect(!missing_result.has_value() &&
             missing_result.error().code == cms::ErrorCode::not_found,
         "missing archive object fails not_found");

  auto bad_sha = ObjectRef{
      .bucket = "tasks", .key = "archives/t1.zip", .sha256_hex = "short", .size_bytes = 0};
  const auto bad_sha_result = resolve_task_archive_ref(bad_sha, reader);
  expect(!bad_sha_result.has_value() &&
             bad_sha_result.error().code == cms::ErrorCode::invalid_argument,
         "malformed archive digest is rejected before stat");

  auto no_bucket = ObjectRef{
      .bucket = {}, .key = "archives/t1.zip", .sha256_hex = sha, .size_bytes = 0};
  expect(!resolve_task_archive_ref(no_bucket, reader).has_value(),
         "archive without a bucket is rejected");

  reader.put_object("tasks", "archives/empty.zip", "");
  auto empty_object = ObjectRef{
      .bucket = "tasks", .key = "archives/empty.zip", .sha256_hex = sha, .size_bytes = 0};
  const auto empty_result = resolve_task_archive_ref(empty_object, reader);
  expect(!empty_result.has_value() &&
             empty_result.error().code == cms::ErrorCode::invalid_argument,
         "empty archive object is rejected");
}

struct StartedServers {
  std::vector<std::unique_ptr<grpc::Server>> servers;
  ~StartedServers() { shutdown(); }
  [[nodiscard]] auto last_server() const -> grpc::Server* {
    return servers.empty() ? nullptr : servers.back().get();
  }
  void shutdown() {
    for (auto& server : servers) {
      if (server != nullptr) {
        server->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(2));
      }
    }
    servers.clear();
  }
};

auto start_inprocess_server(cms::rpc::RpcServer& server, grpc::Service* service,
                            StartedServers& started_servers, int& port) -> bool {
  server.register_service(service);
  auto started = server.start();
  if (!started.has_value()) {
    std::cerr << "server start failed: " << started.error().message << '\n';
    return false;
  }
  port = server.bound_port();
  started_servers.servers.push_back(std::move(*started));
  return true;
}

auto make_channel_for(const CertFixtures& certs, int port, std::string_view client_name,
                      std::string_view server_san, std::string_view target_service)
    -> std::shared_ptr<grpc::Channel> {
  auto config = cms::rpc::ChannelConfig{};
  config.target = "127.0.0.1:" + std::to_string(port);
  config.mtls = certs.tls(std::string{client_name}, "cms-" + std::string{client_name});
  config.expected_peer_san = "cms-" + std::string{server_san};
  config.target_service = std::string{target_service};
  auto channel = cms::rpc::make_channel(config);
  if (!channel.has_value()) {
    std::cerr << "channel failed: " << channel.error().message << '\n';
    return nullptr;
  }
  return *channel;
}

void add_call_metadata(grpc::ClientContext& context, const std::string& token) {
  context.AddMetadata("x-cms-assertion", token);
  context.AddMetadata("x-request-id", "req-w7");
  context.AddMetadata("traceparent", std::string{TRACEPARENT});
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
}

void test_live_grpc(const CertFixtures& certs, std::string_view dsn) {
  using cms::submission::SubmissionStore;
  auto started_servers = StartedServers{};
  auto auth_service = FakeAuthService{};
  auto bank_service = FakeBankService{};
  auto classroom_service = FakeClassroomService{};
  const auto archive_bytes = std::string{"task-archive-bytes-v1"};
  const auto archive_sha = cms::store::sha256_hex(archive_bytes);
  const auto archive_bucket = std::string{"tasks"};
  const auto archive_key = std::string{"archives/w7-task.zip"};
  bank_service.set_task(FakeBankTask{
      .archive_bucket = archive_bucket,
      .archive_key = archive_key,
      .archive_sha256_hex = archive_sha,
      .archive_size_bytes = 0,
  });

  auto static_keys = std::make_shared<cms::rpc::StaticKeySource>();
  static_keys->add_keypair("k1", auth_service.keypair());

  auto auth_server = std::make_unique<cms::rpc::RpcServer>(cms::rpc::RpcServerConfig{
      .listen_addr = "127.0.0.1:0",
      .service_name = "auth",
      .mtls = certs.tls("auth", "cms-auth"),
      .allowed_peer_sans = {"cms-submission", "cms-gateway"},
      .key_source = static_keys,
      .enable_health = false,
      .enable_reflection = false,
      .sync_options = {},
      .extra_exempt_methods = {},
  });
  auto bank_server = std::make_unique<cms::rpc::RpcServer>(cms::rpc::RpcServerConfig{
      .listen_addr = "127.0.0.1:0",
      .service_name = "bank",
      .mtls = certs.tls("bank", "cms-bank"),
      .allowed_peer_sans = {"cms-submission"},
      .key_source = static_keys,
      .enable_health = false,
      .enable_reflection = false,
      .sync_options = {},
      .extra_exempt_methods = {},
  });
  auto classroom_server = std::make_unique<cms::rpc::RpcServer>(cms::rpc::RpcServerConfig{
      .listen_addr = "127.0.0.1:0",
      .service_name = "classroom",
      .mtls = certs.tls("classroom", "cms-classroom"),
      .allowed_peer_sans = {"cms-submission"},
      .key_source = static_keys,
      .enable_health = false,
      .enable_reflection = false,
      .sync_options = {},
      .extra_exempt_methods = {},
  });
  int auth_port = 0;
  int bank_port = 0;
  int classroom_port = 0;
  expect(start_inprocess_server(*auth_server, &auth_service, started_servers, auth_port),
         "in-process auth server starts");
  expect(start_inprocess_server(*bank_server, &bank_service, started_servers, bank_port),
         "in-process bank server starts");
  expect(start_inprocess_server(*classroom_server, &classroom_service, started_servers,
                                classroom_port),
         "in-process classroom server starts");

  auto auth_channel = make_channel_for(certs, auth_port, "submission", "auth", "auth");
  auto bank_channel = make_channel_for(certs, bank_port, "submission", "bank", "bank");
  auto classroom_channel =
      make_channel_for(certs, classroom_port, "submission", "classroom", "classroom");
  expect(auth_channel != nullptr && bank_channel != nullptr && classroom_channel != nullptr,
         "submission outbound channels build");
  if (auth_channel == nullptr || bank_channel == nullptr || classroom_channel == nullptr) {
    started_servers.shutdown();
    return;
  }
  auto provider = std::make_shared<cms::rpc::AuthAssertionProvider>(
      cms::rpc::AuthAssertionProvider::Options{.auth_channel = auth_channel, .ttl_seconds = 60});
  auto bank_source = cms::submission::GrpcBankGradingSource{bank_channel, provider};
  auto classroom_source = cms::submission::GrpcClassroomEligibilitySource{classroom_channel, provider};

  auto pool_config = cms::db::PoolConfig{};
  pool_config.dsn = std::string{dsn};
  pool_config.min_connections = 1;
  pool_config.max_connections = 4;
  pool_config.acquire_timeout_ms = 5000;
  pool_config.statement_timeout_ms = 5000;
  auto pool = cms::db::PgPool::create(pool_config);
  expect(pool.has_value(), "connect live submission PG pool");
  if (!pool.has_value()) {
    started_servers.shutdown();
    return;
  }
  auto source_store = MemorySourceStore{};
  source_store.put_object(archive_bucket, archive_key, archive_bytes);
  auto store = SubmissionStore{**pool, source_store};
  auto hub = cms::submission::JudgeEventStreamHub{};
  auto service = cms::submission::SubmissionServiceImpl{store, source_store, bank_source,
                                                        classroom_source, hub};
  auto submission_server = std::make_unique<cms::rpc::RpcServer>(cms::rpc::RpcServerConfig{
      .listen_addr = "127.0.0.1:0",
      .service_name = "submission",
      .mtls = certs.tls("submission", "cms-submission"),
      .allowed_peer_sans = {"cms-gateway", "cms-classroom"},
      .key_source = static_keys,
      .enable_health = false,
      .enable_reflection = false,
      .sync_options = {},
      .extra_exempt_methods = {},
  });
  int submission_port = 0;
  expect(start_inprocess_server(*submission_server, &service, started_servers, submission_port),
         "in-process submission server starts");
  if (submission_port == 0) {
    started_servers.shutdown();
    return;
  }
  auto gateway_channel =
      make_channel_for(certs, submission_port, "gateway", "submission", "submission");
  expect(gateway_channel != nullptr, "gateway channel to submission builds");
  auto submission_classroom_channel =
      make_channel_for(certs, submission_port, "classroom", "submission", "submission");
  expect(submission_classroom_channel != nullptr, "classroom channel to submission builds");
  if (gateway_channel == nullptr || submission_classroom_channel == nullptr) {
    started_servers.shutdown();
    return;
  }
  auto stub = cms::v1::SubmissionService::NewStub(gateway_channel);
  auto classroom_stub = cms::v1::SubmissionService::NewStub(submission_classroom_channel);
  const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const auto learner_id = "01950000-0000-7000-8000-0000000000c1";
  const auto classroom_id = "01950000-0000-7000-8000-0000000000c2";
  const auto assignment_id = "01950000-0000-7000-8000-0000000000c3";
  const auto task_id = "w7-submission-task-" + stamp;
  const auto learner_token = mint_token(auth_service.keypair(), "submission", learner_id,
                                        "learner", {"submission:read"}, "cms-gateway");
  expect(!learner_token.empty(), "learner gateway assertion minted");
  const auto service_token = mint_token(auth_service.keypair(), "submission", "cms-gateway",
                                        "service", {"submission:read", "submission:grade"},
                                        "cms-gateway");
  expect(!service_token.empty(), "service gateway assertion minted");
  const auto classroom_token = mint_token(auth_service.keypair(), "submission", "cms-classroom",
                                          "service", {"submission:read"}, "cms-classroom");
  expect(!classroom_token.empty(), "classroom service assertion minted");

  auto created_id = std::string{};
  auto created_run = std::string{};
  {
    grpc::ClientContext context;
    add_call_metadata(context, learner_token);
    auto request = cms::v1::CreateSubmissionRequest{};
    request.set_idempotency_key("w7-create-" + stamp);
    request.mutable_task_ref()->set_task_id(task_id);
    request.mutable_task_ref()->set_task_version(1);
    request.set_classroom_id(classroom_id);
    request.set_assignment_id(assignment_id);
    request.set_language(cms::v1::LANGUAGE_ID_CPP17);
    request.set_source_bytes("int main() { return 0; }\n");
    auto response = cms::v1::CreateSubmissionResponse{};
    const auto status = stub->CreateSubmission(&context, request, &response);
    expect(status.ok(), "CreateSubmission succeeds over mTLS gRPC");
    if (status.ok()) {
      created_id = response.submission_id();
      created_run = response.run_id();
      expect(!created_id.empty() && !created_run.empty(), "CreateSubmission returns identifiers");
      expect(response.job_id() == response.run_id(), "CreateSubmission job_id equals run_id");
      expect(response.stream_topic() == "cms.judge.events.submission." + response.job_id(),
             "CreateSubmission stream_topic matches judge subject");
      expect(response.status() == cms::v1::SUBMISSION_STATUS_QUEUED,
             "CreateSubmission returns queued status");
      expect(response.in_olympiad_window(), "CreateSubmission applies classroom window");
      expect(response.has_submitted_at() && response.submitted_at().seconds() > 0,
             "CreateSubmission returns submitted_at timestamp");
    }
  }
  expect(bank_service.calls() == 1, "CreateSubmission fetched grading inputs from Bank");
  expect(classroom_service.calls() == 1, "CreateSubmission checked classroom eligibility");
  expect(source_store.size_calls() == 1 && source_store.read_calls() == 0,
         "CreateSubmission resolved the zero archive size by HEAD stat without reading the body");
  if (created_id.empty()) {
    started_servers.shutdown();
    return;
  }
  {
    auto connection = (*pool)->acquire();
    expect(connection.has_value(), "acquire connection for archive size check");
    if (connection.has_value()) {
      const std::array<cms::db::PgParam, 1> params{cms::db::PgParam::text(created_id)};
      auto rows = connection->exec_params(
          "SELECT task_archive_size_bytes::text FROM submissions WHERE id = $1::uuid", params);
      expect(rows.has_value() && rows->row_count() == 1 &&
                 rows->text(0, 0) == std::to_string(archive_bytes.size()),
             "CreateSubmission persists the resolved archive size on the submission row");
    }
  }
  {
    grpc::ClientContext context;
    add_call_metadata(context, learner_token);
    auto request = cms::v1::GetSubmissionRequest{};
    request.set_submission_id(created_id);
    request.set_include_source(true);
    auto response = cms::v1::GetSubmissionResponse{};
    const auto status = stub->GetSubmission(&context, request, &response);
    expect(status.ok(), "GetSubmission succeeds");
    if (status.ok()) {
      expect(response.submission().has_active_run(), "GetSubmission returns active_run");
      expect(response.submission().job_id() == created_run, "GetSubmission job_id populated");
      expect(response.submission().stream_topic() ==
                 "cms.judge.events.submission." + created_run,
             "GetSubmission stream_topic populated");
      expect(response.submission().active_run().job_id() == created_run,
             "active_run job_id populated");
      expect(response.submission().active_run().status() == cms::v1::SUBMISSION_STATUS_QUEUED,
             "active_run status maps");
      expect(response.submission().task_ref().task_id() == task_id,
             "GetSubmission task_ref matches");
      expect(response.source_bytes() == "int main() { return 0; }\n",
             "GetSubmission include_source returns stored source");
    }
  }
  {
    grpc::ClientContext context;
    add_call_metadata(context, learner_token);
    auto request = cms::v1::ListSubmissionsRequest{};
    request.set_principal_id(learner_id);
    auto response = cms::v1::ListSubmissionsResponse{};
    const auto status = stub->ListSubmissions(&context, request, &response);
    expect(status.ok(), "ListSubmissions succeeds");
    if (status.ok()) {
      const auto found = std::any_of(
          response.submissions().begin(), response.submissions().end(),
          [&](const cms::v1::SubmissionDetail& detail) {
            return detail.submission_id() == created_id;
          });
      expect(found, "ListSubmissions includes created submission");
    }
  }
  {
    grpc::ClientContext context;
    add_call_metadata(context, classroom_token);
    auto request = cms::v1::GetSubmissionRequest{};
    request.set_submission_id(created_id);
    request.set_include_source(true);
    auto response = cms::v1::GetSubmissionResponse{};
    const auto status = classroom_stub->GetSubmission(&context, request, &response);
    expect(status.ok(),
           "classroom service with peer SAN cms-classroom reads submission and source");
    if (status.ok()) {
      expect(response.source_bytes() == "int main() { return 0; }\n",
             "classroom peer receives verified source bytes");
    }
  }
  auto active_run = created_run;
  {
    grpc::ClientContext context;
    add_call_metadata(context, service_token);
    auto request = cms::v1::TriggerRejudgeRequest{};
    request.set_idempotency_key("w7-rejudge-" + stamp);
    request.set_submission_id(created_id);
    request.set_reason("rejudge after source fix");
    auto response = cms::v1::TriggerRejudgeResponse{};
    const auto status = stub->TriggerRejudge(&context, request, &response);
    expect(status.ok(), "TriggerRejudge succeeds");
    if (status.ok()) {
      expect(response.run_number() == 2, "TriggerRejudge appends run number 2");
      expect(!response.run_id().empty(), "TriggerRejudge returns run id");
      active_run = response.run_id();
    }
  }
  {
    grpc::ClientContext context;
    add_call_metadata(context, service_token);
    auto request = cms::v1::SetScoringPolicyRequest{};
    request.set_idempotency_key("w7-policy-" + stamp);
    request.set_scope_kind(cms::v1::SCORING_SCOPE_KIND_TASK);
    request.set_scope_id(task_id);
    request.set_scoring_mode(cms::v1::SCORING_MODE_BEST_PER_SUBTASK);
    request.set_fail_fast_subtask(true);
    request.set_expose_full_test_diagnostics(true);
    request.set_subtask_weights_json("{}");
    auto response = cms::v1::SetScoringPolicyResponse{};
    const auto status = stub->SetScoringPolicy(&context, request, &response);
    expect(status.ok(), "SetScoringPolicy succeeds");
    if (status.ok()) {
      expect(!response.policy_id().empty(), "SetScoringPolicy returns policy id");
    }
  }
  {
    grpc::ClientContext context;
    add_call_metadata(context, learner_token);
    auto request = cms::v1::StreamJudgeEventsRequest{};
    request.set_submission_id(created_id);
    request.set_after_event_seq(0);
    auto reader = stub->StreamJudgeEvents(&context, request);
    auto publisher = std::thread([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      auto event = cms::judge::wire::JudgeEvent{};
      event.job_id = active_run;
      event.job_kind = cms::judge::wire::JudgeJobKind::submission;
      event.submission_id = created_id;
      event.run_id = active_run;
      event.event_seq = 1;
      event.event_kind = cms::judge::wire::JudgeEventKind::compiling;
      event.occurred_at_epoch_ms = 1766592000000;
      hub.publish(event);
    });
    auto message = cms::v1::JudgeEvent{};
    const auto read_ok = reader->Read(&message);
    publisher.join();
    expect(read_ok, "StreamJudgeEvents delivers a live judge event");
    if (read_ok) {
      expect(message.job_id() == active_run && message.run_id() == active_run,
             "streamed event carries run identifiers");
      expect(message.event_kind() == cms::v1::JUDGE_EVENT_KIND_COMPILING,
             "streamed event carries event kind");
      expect(message.event_seq() == 1, "streamed event carries sequence");
    }
    context.TryCancel();
    static_cast<void>(reader->Finish());
  }
  const auto create_with_bank = [&](std::string_view label, FakeBankTask task) -> grpc::Status {
    bank_service.set_task(std::move(task));
    grpc::ClientContext context;
    add_call_metadata(context, learner_token);
    auto request = cms::v1::CreateSubmissionRequest{};
    request.set_idempotency_key("w7-" + std::string{label} + "-" + stamp);
    request.mutable_task_ref()->set_task_id(task_id);
    request.mutable_task_ref()->set_task_version(1);
    request.set_classroom_id(classroom_id);
    request.set_assignment_id(assignment_id);
    request.set_language(cms::v1::LANGUAGE_ID_CPP17);
    request.set_source_bytes("int main() { return 1; }\n");
    auto response = cms::v1::CreateSubmissionResponse{};
    return stub->CreateSubmission(&context, request, &response);
  };
  const auto explicit_size_task = FakeBankTask{
      .archive_bucket = archive_bucket,
      .archive_key = archive_key,
      .archive_sha256_hex = archive_sha,
      .archive_size_bytes = static_cast<std::int64_t>(archive_bytes.size()),
  };
  source_store.reset_calls();
  expect(create_with_bank("explicit-size", explicit_size_task).ok(),
         "CreateSubmission with an explicit valid archive size succeeds");
  expect(source_store.size_calls() == 0 && source_store.read_calls() == 0,
         "explicit valid archive size passes through without contacting the object store");
  expect(create_with_bank("over-bound",
                          FakeBankTask{.archive_bucket = archive_bucket,
                                       .archive_key = archive_key,
                                       .archive_sha256_hex = archive_sha,
                                       .archive_size_bytes =
                                           cms::judge::nsjail::MAX_ARCHIVE_BUNDLE_BYTES + 1})
                 .error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "explicit archive size over the bundle bound fails invalid_argument");
  expect(create_with_bank("negative-size",
                          FakeBankTask{.archive_bucket = archive_bucket,
                                       .archive_key = archive_key,
                                       .archive_sha256_hex = archive_sha,
                                       .archive_size_bytes = -5})
                 .error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "explicit negative archive size fails invalid_argument");
  expect(create_with_bank("bad-time-limit",
                          FakeBankTask{.archive_bucket = archive_bucket,
                                       .archive_key = archive_key,
                                       .archive_sha256_hex = archive_sha,
                                       .archive_size_bytes = 0,
                                       .time_limit_ms = 700'000})
                 .error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "explicit out-of-range task time limit still fails invalid_argument");
  expect(create_with_bank("missing-archive",
                          FakeBankTask{.archive_bucket = archive_bucket,
                                       .archive_key = "archives/missing.zip",
                                       .archive_sha256_hex = archive_sha,
                                       .archive_size_bytes = 0})
                 .error_code() == grpc::StatusCode::NOT_FOUND,
         "zero archive size with a missing object fails not_found");
  expect(create_with_bank("bad-archive-sha",
                          FakeBankTask{.archive_bucket = archive_bucket,
                                       .archive_key = archive_key,
                                       .archive_sha256_hex = "not-a-digest",
                                       .archive_size_bytes = 0})
                 .error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "zero archive size with a malformed bank digest fails invalid_argument");
  // Service sends teacher assertions; a teacher is a human actor, never a service bypass.
  {
    const auto teacher_id = "01950000-0000-7000-8000-0000000000c9";
    const auto teacher_token = mint_token(auth_service.keypair(), "submission", teacher_id,
                                          "teacher", {"submission:read"}, "cms-gateway");
    expect(!teacher_token.empty(), "teacher gateway assertion minted");
    grpc::ClientContext read_context;
    add_call_metadata(read_context, teacher_token);
    auto read_request = cms::v1::GetSubmissionRequest{};
    read_request.set_submission_id(created_id);
    auto read_response = cms::v1::GetSubmissionResponse{};
    const auto read_status = stub->GetSubmission(&read_context, read_request, &read_response);
    expect(read_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "teacher actor kind maps to ActorKind::teacher without service bypass");
    grpc::ClientContext list_context;
    add_call_metadata(list_context, teacher_token);
    auto list_request = cms::v1::ListSubmissionsRequest{};
    auto list_response = cms::v1::ListSubmissionsResponse{};
    const auto list_status = stub->ListSubmissions(&list_context, list_request, &list_response);
    expect(list_status.ok(), "teacher assertion is accepted as a human actor kind");
    if (list_status.ok()) {
      expect(list_response.submissions_size() == 0,
             "teacher list stays scoped to the teacher's own submissions");
    }
  }
  // E-5: open StreamJudgeEvents streams must not block graceful shutdown.
  {
    grpc::ClientContext stream_context;
    add_call_metadata(stream_context, learner_token);
    auto srequest = cms::v1::StreamJudgeEventsRequest{};
    srequest.set_submission_id(created_id);
    srequest.set_run_id(active_run);
    srequest.set_after_event_seq(0);
    auto stream_reader = stub->StreamJudgeEvents(&stream_context, srequest);
    const auto registered = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (hub.subscriber_count() < 1 && std::chrono::steady_clock::now() < registered) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    expect(hub.subscriber_count() >= 1, "stream subscriber registered before close_all");
    auto read_finished = std::atomic<bool>{false};
    auto read_ok = std::atomic<bool>{true};
    std::thread reader_thread([&] {
      cms::v1::JudgeEvent event;
      read_ok.store(stream_reader->Read(&event));
      read_finished.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto close_start = std::chrono::steady_clock::now();
    hub.close_all();
    const auto close_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!read_finished.load() && std::chrono::steady_clock::now() < close_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(read_finished.load(), "close_all ends an open judge event stream");
    expect(std::chrono::steady_clock::now() - close_start < std::chrono::seconds(2),
           "closing active streams does not wait for the stream timeout");
    if (!read_finished.load()) {
      stream_context.TryCancel();
    }
    reader_thread.join();
    expect(!read_ok.load(), "closed stream reports end of stream to the client");
    static_cast<void>(stream_reader->Finish());
  }
  {
    grpc::ClientContext shutdown_context;
    add_call_metadata(shutdown_context, learner_token);
    auto srequest = cms::v1::StreamJudgeEventsRequest{};
    srequest.set_submission_id(created_id);
    srequest.set_run_id(active_run);
    auto stream_reader = stub->StreamJudgeEvents(&shutdown_context, srequest);
    const auto registered = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (hub.subscriber_count() < 1 && std::chrono::steady_clock::now() < registered) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    expect(hub.subscriber_count() >= 1, "second stream subscriber registered before Shutdown");
    auto read_finished = std::atomic<bool>{false};
    std::thread reader_thread([&] {
      cms::v1::JudgeEvent event;
      static_cast<void>(stream_reader->Read(&event));
      read_finished.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto shutdown_start = std::chrono::steady_clock::now();
    auto* running_submission = started_servers.last_server();
    expect(running_submission != nullptr, "submission gRPC server is running before shutdown");
    if (running_submission != nullptr) {
      running_submission->Shutdown(std::chrono::system_clock::now() +
                                   std::chrono::milliseconds(500));
    }
    const auto shutdown_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!read_finished.load() && std::chrono::steady_clock::now() < shutdown_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(read_finished.load(), "server Shutdown(deadline) cancels an open judge event stream");
    expect(std::chrono::steady_clock::now() - shutdown_start < std::chrono::seconds(3),
           "Shutdown(deadline) returns without waiting for stream completion");
    if (!read_finished.load()) {
      shutdown_context.TryCancel();
    }
    reader_thread.join();
    static_cast<void>(stream_reader->Finish());
  }
  static_cast<void>(submission_server);
  started_servers.shutdown();
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    std::cerr << "libsodium init failed\n";
    return 1;
  }
  test_endpoint_target();
  test_timestamp_mapping();
  test_proto_enum_mapping();
  test_archive_size_resolution();
  const char* dsn = std::getenv("CMS_WAVE4_SUBMISSION_DSN");
  if (dsn != nullptr) {
    auto certs = CertFixtures{};
    if (certs.generate()) {
      test_live_grpc(certs, dsn);
    } else {
      expect(false, "openssl certificate fixture generation");
    }
  } else {
    std::cout << "CMS_WAVE4_SUBMISSION_DSN not set; skipped live gRPC service tests\n";
  }
  if (g_failures != 0) {
    std::cerr << g_failures << " service test(s) failed\n";
    return 1;
  }
  std::cout << "cms_submission_service_tests: all checks passed\n";
  return 0;
}
