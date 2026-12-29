#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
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
#include <utility>
#include <vector>

#include <unistd.h>

#include <grpcpp/grpcpp.h>
#include <sodium.h>

#include <cms/authz/policy.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/task_cache.hpp>
#include <cms/gateway/live.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/gateway/sse.hpp>
#include <cms/gateway/worker_pool.hpp>

#include "live_common.hpp"
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/server.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>
#include <cms/v1/bank.grpc.pb.h>
#include <cms/v1/classroom.grpc.pb.h>
#include <cms/v1/control.grpc.pb.h>
#include <cms/v1/control.pb.h>
#include <cms/v1/judge.grpc.pb.h>
#include <cms/v1/submission.grpc.pb.h>

namespace {

int g_failures = 0;

void check(bool condition, std::string_view label, int line) {
  if (!condition) {
    std::cerr << "FAIL [line " << line << "]: " << label << '\n';
    ++g_failures;
  }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

using cms::gateway::ActorKind;
using cms::gateway::RequestContext;
using cms::gateway::SessionActor;

std::int64_t now_seconds() { return static_cast<std::int64_t>(std::time(nullptr)); }

bool run(const std::string& command) { return std::system(command.c_str()) == 0; }

struct CertFixtures {
  std::filesystem::path dir;
  bool ok{false};

  ~CertFixtures() {
    std::error_code ec;
    if (!dir.empty()) {
      std::filesystem::remove_all(dir, ec);
    }
  }

  bool generate() {
    std::error_code ec;
    dir = std::filesystem::temp_directory_path() /
          ("cms_gateway_live_test_" + std::to_string(static_cast<long long>(::getpid())));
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
    ok = issue("gateway", "cms-gateway") && issue("auth", "cms-auth") &&
         issue("bank", "cms-bank") && issue("classroom", "cms-classroom") &&
         issue("submission", "cms-submission") && issue("control", "cms-control");
    return ok;
  }

  bool issue(const std::string& name, const std::string& san) {
    const auto prefix = (dir / name).string();
    if (!run("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1")) {
      return false;
    }
    if (!run("openssl req -new -key " + prefix + ".key -out " + prefix + ".csr -subj \"/CN=" +
             san + "\" >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "subjectAltName=DNS:" << san << "\nbasicConstraints=CA:FALSE\n";
    }
    return run("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / "ca.crt").string() +
               " -CAkey " + (dir / "ca.key").string() + " -CAcreateserial -out " + prefix +
               ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
  }

  cms::rpc::MtlsConfig tls(const std::string& name, const std::string& identity) const {
    return cms::rpc::MtlsConfig{.cert_path = (dir / (name + ".crt")).string(),
                                .key_path = (dir / (name + ".key")).string(),
                                .ca_bundle_path = (dir / "ca.crt").string(),
                                .refresh_interval_seconds = 30,
                                .allowed_peer_sans = {},
                                .identity = identity};
  }
};

std::string capability_name(cms::v1::Capability capability) {
  const int index = static_cast<int>(capability) - 1;
  if (index < 0 || static_cast<std::size_t>(index) >= cms::authz::CAPABILITY_TABLE.size()) {
    return {};
  }
  return std::string(cms::authz::CAPABILITY_TABLE[static_cast<std::size_t>(index)].name);
}

std::string actor_kind_token(cms::v1::ActorKind kind) {
  switch (kind) {
    case cms::v1::ACTOR_KIND_ADMIN:
      return "admin";
    case cms::v1::ACTOR_KIND_TEACHER:
      return "teacher";
    case cms::v1::ACTOR_KIND_SERVICE:
      return "service";
    default:
      return "learner";
  }
}

struct MintState {
  std::unique_ptr<cms::crypto::Ed25519Keypair> keypair;
  std::mutex mutex;
  int mint_count{0};
};

class StubAuthService final : public cms::v1::AuthService::Service {
 public:
  explicit StubAuthService(std::shared_ptr<MintState> state) : state_(std::move(state)) {}

  void set_mint_delay_ms(int delay_ms) { mint_delay_ms_.store(delay_ms); }

  grpc::Status MintServiceAssertion(grpc::ServerContext*, const cms::v1::MintServiceAssertionRequest* request,
                                    cms::v1::MintServiceAssertionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    const int mint_delay = mint_delay_ms_.load();
    if (mint_delay > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(mint_delay));
    }
    cms::crypto::AssertionClaims claims;
    claims.iss = "cms-auth";
    claims.aud = request->target_service();
    claims.sub = request->subject().id();
    claims.actor_kind = actor_kind_token(request->subject().kind());
    claims.iat = now_seconds();
    claims.exp = claims.iat + (request->ttl_seconds() == 0 ? 60 : request->ttl_seconds());
    claims.jti = "jti-" + std::to_string(++mint_counter_);
    claims.peer_san = call->peer_san;
    claims.kid = "k1";
    for (const auto cap : request->subject().capabilities()) {
      const std::string name = capability_name(static_cast<cms::v1::Capability>(cap));
      if (!name.empty()) {
        claims.caps.push_back(name);
      }
    }
    auto token = cms::crypto::mint_assertion(*state_->keypair, claims);
    if (!token) {
      return cms::rpc::to_grpc_status(token.error());
    }
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      ++state_->mint_count;
      last_mint_caps_ = claims.caps;
      last_mint_sub_ = claims.sub;
      last_mint_kind_ = claims.actor_kind;
    }
    response->set_paseto_assertion(*token);
    response->mutable_expires_at()->set_seconds(claims.exp);
    return grpc::Status::OK;
  }

  grpc::Status VerifyBrowserSession(grpc::ServerContext*,
                                    const cms::v1::VerifyBrowserSessionRequest* request,
                                    cms::v1::VerifyBrowserSessionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->opaque_session_token() == "expired") {
      response->set_valid(false);
      response->set_failure_reason("session_expired");
      return grpc::Status::OK;
    }
    if (request->is_state_changing() && request->csrf_token() != "csrf-ok") {
      response->set_valid(false);
      response->set_failure_reason("csrf_mismatch");
      return grpc::Status::OK;
    }
    if (request->opaque_session_token() == "teacher-token") {
      response->set_valid(true);
      auto* teacher_session = response->mutable_session();
      teacher_session->set_session_id("sid-teacher");
      teacher_session->set_family_id("fam-teacher");
      teacher_session->set_display_name("Test Teacher");
      teacher_session->set_preferred_locale(cms::v1::LOCALE_EN);
      teacher_session->mutable_expires_at()->set_seconds(now_seconds() + 1800);
      auto* teacher_actor = teacher_session->mutable_actor();
      teacher_actor->set_kind(cms::v1::ACTOR_KIND_TEACHER);
      teacher_actor->set_id("01950000-0000-7000-8000-000000000003");
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_CONTENT_WRITE);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_SUBMISSION_READ);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_CLASSROOM_READ);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_CLASSROOM_MANAGE);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_SETTINGS_WRITE);
      teacher_actor->add_capabilities(cms::v1::CAPABILITY_AUDIT_READ);
      return grpc::Status::OK;
    }
    response->set_valid(true);
    auto* session = response->mutable_session();
    session->set_session_id("sid-1");
    session->set_family_id("fam-1");
    session->set_display_name("Test Learner");
    session->set_preferred_locale(cms::v1::LOCALE_EN);
    session->mutable_expires_at()->set_seconds(now_seconds() + 1800);
    session->set_rotation_recommended(request->opaque_session_token() == "rotate-me");
    auto* actor = session->mutable_actor();
    actor->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    actor->set_id("01950000-0000-7000-8000-000000000001");
    actor->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
    actor->add_capabilities(cms::v1::CAPABILITY_SUBMISSION_READ);
    return grpc::Status::OK;
  }

  grpc::Status RotateBrowserSession(grpc::ServerContext*,
                                    const cms::v1::RotateBrowserSessionRequest* request,
                                    cms::v1::RotateBrowserSessionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_rotate_token_ = request->opaque_session_token();
    }
    response->set_opaque_session_token("rotated-token");
    response->set_csrf_token("rotated-csrf");
    auto* session = response->mutable_session();
    session->set_session_id("sid-1");
    session->set_display_name("Test Learner");
    session->set_preferred_locale(cms::v1::LOCALE_EN);
    session->mutable_actor()->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    session->mutable_actor()->set_id("01950000-0000-7000-8000-000000000001");
    return grpc::Status::OK;
  }

  grpc::Status RevokeBrowserSession(grpc::ServerContext*,
                                    const cms::v1::RevokeBrowserSessionRequest* request,
                                    cms::v1::RevokeBrowserSessionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_revoked_session_ = request->session_id();
    }
    response->set_revoked_count(1);
    return grpc::Status::OK;
  }

  grpc::Status ElevateStepUp(grpc::ServerContext*, const cms::v1::ElevateStepUpRequest* request,
                             cms::v1::ElevateStepUpResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->totp_code() != "123456") {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "bad code");
    }
    response->set_rotated_session_token("step-token");
    response->set_rotated_csrf_token("step-csrf");
    response->mutable_step_up_expires_at()->set_seconds(now_seconds() + 600);
    return grpc::Status::OK;
  }

  grpc::Status CreateBrowserSession(grpc::ServerContext*,
                                    const cms::v1::CreateBrowserSessionRequest* request,
                                    cms::v1::CreateBrowserSessionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_idempotency_key_ = request->idempotency_key();
    }
    if (request->email() == "totp@example.org" && request->password() == "totp-pass") {
      response->set_requires_totp(true);
      response->set_challenge_id("chal-1");
      return grpc::Status::OK;
    }
    if (request->password() != "good") {
      return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "bad credentials");
    }
    response->set_opaque_session_token("sess-token");
    response->set_csrf_token("csrf-token");
    fill_session(response->mutable_session(), "Test Learner");
    return grpc::Status::OK;
  }

  grpc::Status VerifyTotpOrRecovery(grpc::ServerContext*,
                                    const cms::v1::VerifyTotpOrRecoveryRequest* request,
                                    cms::v1::VerifyTotpOrRecoveryResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->challenge_id() != "chal-1" || request->code() != "123456") {
      return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "bad totp");
    }
    response->set_opaque_session_token("totp-session");
    response->set_csrf_token("totp-csrf");
    fill_session(response->mutable_session(), "Totp Learner");
    return grpc::Status::OK;
  }

  grpc::Status BeginPasskeyAssertion(grpc::ServerContext*,
                                     const cms::v1::BeginPasskeyAssertionRequest* request,
                                     cms::v1::BeginPasskeyAssertionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->email().find('@') == std::string::npos) {
      return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid email");
    }
    response->set_challenge_id("pc-1");
    response->set_public_key_options_json("{\"challenge\":\"abc\",\"rpId\":\"example.org\"}");
    return grpc::Status::OK;
  }

  grpc::Status VerifyPasskeyAssertion(grpc::ServerContext*,
                                      const cms::v1::VerifyPasskeyAssertionRequest* request,
                                      cms::v1::VerifyPasskeyAssertionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->challenge_id() != "pc-1" ||
        request->assertion_json().find("cred-ok") == std::string::npos) {
      return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "bad passkey");
    }
    response->set_opaque_session_token("passkey-session");
    response->set_csrf_token("passkey-csrf");
    fill_session(response->mutable_session(), "Passkey Learner");
    return grpc::Status::OK;
  }

  grpc::Status BeginOidcAuthorize(grpc::ServerContext*,
                                  const cms::v1::BeginOidcAuthorizeRequest* request,
                                  cms::v1::BeginOidcAuthorizeResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_redirect_uri_ = request->redirect_uri();
    }
    if (request->provider_id() != "school") {
      return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "unknown provider");
    }
    response->set_authorization_url("https://idp.example.org/authorize?state=st-1");
    response->set_state("st-1");
    return grpc::Status::OK;
  }

  grpc::Status ExchangeOidcCallback(grpc::ServerContext*,
                                    const cms::v1::ExchangeOidcCallbackRequest* request,
                                    cms::v1::ExchangeOidcCallbackResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->authorization_code() != "oidc-ok" || request->state() != "st-1") {
      return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "bad oidc callback");
    }
    response->set_opaque_session_token("oidc-session");
    response->set_csrf_token("oidc-csrf");
    fill_session(response->mutable_session(), "Oidc Learner");
    return grpc::Status::OK;
  }

  grpc::Status IntrospectApiCredential(grpc::ServerContext*,
                                       const cms::v1::IntrospectApiCredentialRequest* request,
                                       cms::v1::IntrospectApiCredentialResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    if (request->bearer_token() != "cmsl_pat_good") {
      response->set_active(false);
      return grpc::Status::OK;
    }
    response->set_active(true);
    response->set_token_id("tok-1");
    response->set_display_name("API Learner");
    response->set_preferred_locale(cms::v1::LOCALE_TH);
    auto* actor = response->mutable_actor();
    actor->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    actor->set_id("01950000-0000-7000-8000-000000000002");
    actor->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
    actor->add_capabilities(cms::v1::CAPABILITY_SUBMISSION_READ);
    return grpc::Status::OK;
  }

  grpc::Status GetAccountStats(grpc::ServerContext*, const cms::v1::GetAccountStatsRequest*,
                               cms::v1::GetAccountStatsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    response->set_pending_count(2);
    response->set_active_count(7);
    response->set_total_count(9);
    return grpc::Status::OK;
  }

  grpc::Status ListAccounts(grpc::ServerContext*, const cms::v1::ListAccountsRequest*,
                            cms::v1::ListAccountsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    auto* admin = response->add_accounts();
    admin->set_principal_id("a-1");
    admin->set_email("admin@example.org");
    admin->set_display_name("Test Admin");
    admin->set_role(cms::v1::ACCOUNT_ROLE_ADMIN);
    admin->set_status(cms::v1::PRINCIPAL_STATUS_ACTIVE);
    admin->set_organization_name("School");
    admin->set_is_external(false);
    auto* guest = response->add_accounts();
    guest->set_principal_id("a-2");
    guest->set_email("guest@example.org");
    guest->set_display_name("Guest Lecturer");
    guest->set_role(cms::v1::ACCOUNT_ROLE_TEACHER);
    guest->set_status(cms::v1::PRINCIPAL_STATUS_PENDING);
    guest->set_organization_id("ext-org");
    guest->set_is_external(true);
    response->set_total(2);
    response->mutable_page_info()->set_has_more(false);
    return grpc::Status::OK;
  }

  grpc::Status ResolvePrincipal(grpc::ServerContext*, const cms::v1::ResolvePrincipalRequest* request,
                                cms::v1::ResolvePrincipalResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record_call(*call);
    response->set_display_name("Resolved " + request->principal_id());
    response->set_preferred_locale(cms::v1::LOCALE_EN);
    response->set_status(cms::v1::PRINCIPAL_STATUS_ACTIVE);
    return grpc::Status::OK;
  }

  std::optional<cms::crypto::AssertionClaims> last_claims() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_claims_;
  }

  std::string last_revoked_session() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_revoked_session_;
  }

  std::string last_rotate_token() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_rotate_token_;
  }

  std::string last_redirect_uri() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_redirect_uri_;
  }

  std::string last_idempotency_key() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_idempotency_key_;
  }

 private:
  static void fill_session(cms::v1::SessionContext* session, std::string display_name) {
    session->set_session_id("sid-1");
    session->set_family_id("fam-1");
    session->set_display_name(std::move(display_name));
    session->set_preferred_locale(cms::v1::LOCALE_EN);
    session->mutable_expires_at()->set_seconds(now_seconds() + 1800);
    auto* actor = session->mutable_actor();
    actor->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    actor->set_id("01950000-0000-7000-8000-000000000001");
    actor->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
    actor->add_capabilities(cms::v1::CAPABILITY_SUBMISSION_READ);
  }

  void record_call(const cms::rpc::VerifiedCall& call) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_claims_ = call.claims;
    last_call_assertion_verified_ = call.assertion_verified;
  }

  std::shared_ptr<MintState> state_;
  std::mutex mutex_;
  std::optional<cms::crypto::AssertionClaims> last_claims_;
  bool last_call_assertion_verified_{false};
  std::string last_revoked_session_;
  std::string last_rotate_token_;
  std::string last_redirect_uri_;
  std::string last_idempotency_key_;
  int mint_counter_{0};

 public:
  std::atomic<int> mint_delay_ms_{0};
  std::mutex state_mutex_;
  std::vector<std::string> last_mint_caps_;
  std::string last_mint_sub_;
  std::string last_mint_kind_;
};

class StubBankService final : public cms::v1::BankService::Service {
 public:
  grpc::Status ListTasks(grpc::ServerContext*, const cms::v1::ListTasksRequest* request,
                         cms::v1::ListTasksResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    record(*call, request->principal_id(), request->search(), request->page().page_size());
    auto* first = response->add_tasks();
    first->set_slug("two-sum");
    first->mutable_ref()->set_task_id("task-1");
    first->mutable_ref()->set_task_version(3);
    first->set_title_en("Two Sum");
    first->set_title_th("Two Sum TH");
    first->set_difficulty_label("easy");
    first->set_rating(1200.0);
    first->set_is_solved(true);
    first->add_topic_ids("arrays");
    auto* second = response->add_tasks();
    second->set_slug("a-plus-b");
    second->mutable_ref()->set_task_id("task-2");
    second->set_title_en("A Plus B");
    second->set_difficulty_label("easy");
    second->set_rating(800.0);
    response->set_total(2);
    response->mutable_page_info()->set_next_page_token("cursor-2");
    return grpc::Status::OK;
  }

  grpc::Status GetTask(grpc::ServerContext* context, const cms::v1::GetTaskRequest* request,
                       cms::v1::GetTaskResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++get_task_calls_;
    }
    const auto budget_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               context->deadline() - std::chrono::system_clock::now())
                               .count();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_deadline_budget_ms_ = budget_ms;
    }
    record(*call, request->task_slug(), "", 0);
    if (request->task_slug() == "slow") {
      for (int attempt = 0; attempt < 400 && !context->IsCancelled(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      return grpc::Status::OK;
    }
    if (request->task_slug() != "two-sum") {
      return grpc::Status(grpc::StatusCode::NOT_FOUND, "task not found");
    }
    auto* task = response->mutable_task();
    task->set_slug("two-sum");
    task->mutable_summary()->mutable_ref()->set_task_id("task-1");
    task->mutable_summary()->mutable_ref()->set_task_version(3);
    task->mutable_summary()->set_title_en("Two Sum");
    task->mutable_summary()->set_title_th("Two Sum TH");
    task->set_statement_html("<p>Find two numbers.</p>");
    task->set_time_limit_ms(2000);
    task->set_memory_limit_kb(262144);
    task->set_starter_source("int main() {}");
    task->add_language_tokens("cpp");
    task->add_language_tokens("python");
    auto* example = task->add_examples();
    example->set_input("1 2\n");
    example->set_output("3\n");
    task->set_difficulty_label("easy");
    task->set_rating(1200.0);
    return grpc::Status::OK;
  }

  grpc::Status PreviewStatement(grpc::ServerContext*,
                                const cms::v1::PreviewStatementRequest* request,
                                cms::v1::PreviewStatementResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_preview_source_ = request->markdown_source();
      last_preview_locale_tag_ = request->locale_tag();
    }
    response->set_sanitized_html(
        "<p>Preview</p><math display=\"block\"><mi>x</mi></math>");
    response->add_warnings("warning one");
    return grpc::Status::OK;
  }

  int get_task_calls() {
    std::lock_guard<std::mutex> lock(mutex_);
    return get_task_calls_;
  }
  std::string last_preview_locale_tag() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_preview_locale_tag_;
  }
  std::string last_subject() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_subject_;
  }
  std::string last_audience() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_audience_;
  }
  std::vector<std::string> last_caps() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_caps_;
  }
  std::int64_t last_deadline_budget_ms() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_deadline_budget_ms_;
  }

 private:
  void record(const cms::rpc::VerifiedCall& call, std::string principal, std::string search,
              int page_size) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_subject_ = call.claims.sub;
    last_audience_ = call.claims.aud;
    last_caps_ = call.claims.caps;
    last_principal_arg_ = std::move(principal);
    last_search_ = std::move(search);
    last_page_size_ = page_size;
  }

  std::mutex mutex_;
  std::string last_subject_;
  std::string last_audience_;
  std::vector<std::string> last_caps_;
  std::string last_principal_arg_;
  std::string last_search_;
  int last_page_size_{0};
  std::int64_t last_deadline_budget_ms_{0};
  int get_task_calls_{0};
  std::string last_preview_source_;
  std::string last_preview_locale_tag_;
};

class StubClassroomService final : public cms::v1::ClassroomService::Service {
 public:
  grpc::Status ListClassrooms(grpc::ServerContext*,
                              const cms::v1::ListClassroomsRequest*,
                              cms::v1::ListClassroomsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_claims_ = call->claims;
    }
    auto* classroom = response->add_classrooms();
    classroom->set_classroom_id("class-1");
    classroom->set_title("Algorithms 101");
    classroom->set_description("Weekly lessons.");
    classroom->set_role(cms::v1::CLASSROOM_ROLE_LEARNER);
    classroom->set_content_locale("en");
    return grpc::Status::OK;
  }

  grpc::Status GetClassroom(grpc::ServerContext*, const cms::v1::GetClassroomRequest* request,
                            cms::v1::GetClassroomResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (request->classroom_id() != "class-1") {
      return grpc::Status(grpc::StatusCode::NOT_FOUND, "classroom not found");
    }
    response->set_classroom_id("class-1");
    response->set_title("Algorithms 101");
    response->set_description("Weekly lessons and practice.");
    response->set_role(cms::v1::CLASSROOM_ROLE_LEARNER);
    response->set_content_locale("en");
    return grpc::Status::OK;
  }

  grpc::Status ListAnnouncements(grpc::ServerContext*, const cms::v1::ListAnnouncementsRequest*,
                                 cms::v1::ListAnnouncementsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    auto* announcement = response->add_announcements();
    announcement->set_announcement_id("ann-1");
    announcement->set_title("Welcome");
    announcement->set_body_html("<p>Welcome to class.</p>");
    announcement->set_author_display_name("Test Teacher");
    announcement->mutable_posted_at()->set_seconds(1768032000);
    return grpc::Status::OK;
  }

  grpc::Status ListAssignments(grpc::ServerContext*, const cms::v1::ListAssignmentsRequest* request,
                               cms::v1::ListAssignmentsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_principal_ = request->principal_id();
    }
    auto* assignment = response->add_assignments();
    assignment->set_assignment_id("as-1");
    assignment->set_title("Sorting practice");
    assignment->set_task_slug("two-sum");
    assignment->mutable_due_at()->set_seconds(1769904000);
    assignment->set_is_submitted(true);
    assignment->set_score(80.0);
    assignment->set_max_score(100.0);
    assignment->set_late_policy(cms::v1::LATE_POLICY_KIND_PENALTY_PER_DAY);
    return grpc::Status::OK;
  }

  grpc::Status ListMembers(grpc::ServerContext*, const cms::v1::ListMembersRequest*,
                           cms::v1::ListMembersResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    auto* teacher = response->add_members();
    teacher->set_principal_id("p-1");
    teacher->set_display_name("Test Teacher");
    teacher->set_role(cms::v1::CLASSROOM_ROLE_TEACHER);
    auto* learner = response->add_members();
    learner->set_principal_id("p-2");
    learner->set_display_name("Test Learner");
    learner->set_role(cms::v1::CLASSROOM_ROLE_LEARNER);
    learner->set_is_external(true);
    return grpc::Status::OK;
  }

  grpc::Status GetGradebook(grpc::ServerContext*, const cms::v1::GetGradebookRequest*,
                            cms::v1::GetGradebookResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    auto* assignment = response->add_assignments();
    assignment->set_assignment_id("as-1");
    assignment->set_title("Sorting practice");
    auto* row = response->add_rows();
    row->set_principal_id("p-2");
    row->set_display_name("Test Learner");
    auto* cell = row->add_cells();
    cell->set_assignment_id("as-1");
    cell->set_final_score(80.0);
    cell->set_max_score(100.0);
    return grpc::Status::OK;
  }

  grpc::Status ListSimilarityRuns(grpc::ServerContext*,
                                  const cms::v1::ListSimilarityRunsRequest*,
                                  cms::v1::ListSimilarityRunsResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    auto* run = response->add_runs();
    run->set_run_id("run-sim-1");
    run->set_status(cms::v1::SIMILARITY_RUN_STATUS_COMPLETED);
    return grpc::Status::OK;
  }

  grpc::Status GetSimilarityRun(grpc::ServerContext*, const cms::v1::GetSimilarityRunRequest*,
                                cms::v1::GetSimilarityRunResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    response->set_run_id("run-sim-1");
    response->set_status(cms::v1::SIMILARITY_RUN_STATUS_COMPLETED);
    auto* pair = response->add_pairs();
    pair->set_pair_id("pair-1");
    pair->set_left_submission_id("sub-1");
    pair->set_right_submission_id("sub-2");
    pair->set_similarity_score(0.91);
    pair->set_method("winnowing");
    return grpc::Status::OK;
  }

  grpc::Status PostAnnouncement(grpc::ServerContext*,
                                const cms::v1::PostAnnouncementRequest* request,
                                cms::v1::PostAnnouncementResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_announcement_idempotency_ = request->idempotency_key();
      last_announcement_body_ = request->body_html();
    }
    response->set_announcement_id("ann-9");
    response->mutable_posted_at()->set_seconds(1768118400);
    return grpc::Status::OK;
  }

  std::string last_principal() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_principal_;
  }
  std::string last_announcement_idempotency() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_announcement_idempotency_;
  }
  cms::crypto::AssertionClaims last_claims() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_claims_;
  }

 private:
  std::mutex mutex_;
  std::string last_principal_;
  std::string last_announcement_idempotency_;
  std::string last_announcement_body_;
  cms::crypto::AssertionClaims last_claims_;
};

class StubSubmissionService final : public cms::v1::SubmissionService::Service {
 public:
  grpc::Status CreateSubmission(grpc::ServerContext*,
                                const cms::v1::CreateSubmissionRequest* request,
                                cms::v1::CreateSubmissionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_task_id_ = request->task_ref().task_id();
      last_task_version_ = request->task_ref().task_version();
      last_language_ = request->language();
      last_idempotency_ = request->idempotency_key();
      last_source_ = request->source_bytes();
      last_claims_ = call->claims;
    }
    response->set_submission_id("sub-42");
    response->set_run_id("run-42");
    response->set_job_id("run-42");
    response->set_stream_topic("cms.judge.events.submission.run-42");
    response->set_status(cms::v1::SUBMISSION_STATUS_QUEUED);
    return grpc::Status::OK;
  }

  grpc::Status GetSubmission(grpc::ServerContext*, const cms::v1::GetSubmissionRequest* request,
                             cms::v1::GetSubmissionResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    if (request->submission_id() != "sub-42") {
      return grpc::Status(grpc::StatusCode::NOT_FOUND, "submission not found");
    }
    auto* detail = response->mutable_submission();
    detail->set_submission_id("sub-42");
    detail->set_job_id("run-42");
    detail->set_stream_topic("cms.judge.events.submission.run-42");
    auto* run = detail->mutable_active_run();
    run->set_run_id("run-42");
    run->set_status(cms::v1::SUBMISSION_STATUS_FINISHED);
    run->set_verdict(cms::v1::VERDICT_OK);
    run->set_total_score(100.0);
    run->set_max_score(100.0);
    auto* subtask = run->add_subtasks();
    subtask->set_subtask_position(1);
    auto* test_one = subtask->add_testcases();
    test_one->set_test_ordinal(1);
    test_one->set_verdict(cms::v1::VERDICT_OK);
    test_one->set_time_ms(12);
    test_one->set_memory_kb(1024);
    auto* test_two = subtask->add_testcases();
    test_two->set_test_ordinal(2);
    test_two->set_verdict(cms::v1::VERDICT_OK);
    test_two->set_time_ms(15);
    test_two->set_memory_kb(2048);
    response->set_last_seq(2);
    return grpc::Status::OK;
  }

  grpc::Status ListSubmissions(grpc::ServerContext*,
                               const cms::v1::ListSubmissionsRequest*,
                               cms::v1::ListSubmissionsResponse*) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    return grpc::Status::OK;
  }

  grpc::Status StreamJudgeEvents(grpc::ServerContext* context,
                                 const cms::v1::StreamJudgeEventsRequest* request,
                                 grpc::ServerWriter<cms::v1::JudgeEvent>* writer) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_stream_submission_ = request->submission_id();
      last_stream_run_ = request->run_id();
      last_stream_after_ = request->after_event_seq();
      ++stream_calls_;
    }
    if (request->submission_id() == "sub-slow") {
      for (std::int64_t seq = request->after_event_seq() + 1; seq < 2000; ++seq) {
        if (context->IsCancelled()) {
          std::lock_guard<std::mutex> lock(mutex_);
          ++slow_cancels_;
          return grpc::Status::OK;
        }
        cms::v1::JudgeEvent event;
        event.set_job_id(request->run_id());
        event.set_submission_id(request->submission_id());
        event.set_run_id(request->run_id());
        event.set_event_seq(seq);
        event.set_event_kind(cms::v1::JUDGE_EVENT_KIND_TEST_FINISHED);
        event.set_test_ordinal(static_cast<std::int32_t>(seq));
        event.set_verdict(cms::v1::VERDICT_OK);
        if (!writer->Write(event)) {
          std::lock_guard<std::mutex> lock(mutex_);
          ++slow_cancels_;
          return grpc::Status::OK;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      return grpc::Status::OK;
    }
    const auto write_event = [writer](std::int64_t seq, cms::v1::JudgeEventKind kind,
                                      const cms::v1::StreamJudgeEventsRequest& req) {
      cms::v1::JudgeEvent event;
      event.set_job_id(req.run_id());
      event.set_submission_id(req.submission_id());
      event.set_run_id(req.run_id());
      event.set_event_seq(seq);
      event.set_event_kind(kind);
      return event;
    };
    if (request->after_event_seq() < 1) {
      cms::v1::JudgeEvent compiling =
          write_event(1, cms::v1::JUDGE_EVENT_KIND_COMPILING, *request);
      if (!writer->Write(compiling)) {
        return grpc::Status::OK;
      }
    }
    if (request->after_event_seq() < 2) {
      cms::v1::JudgeEvent test =
          write_event(2, cms::v1::JUDGE_EVENT_KIND_TEST_FINISHED, *request);
      test.set_test_ordinal(1);
      test.set_verdict(cms::v1::VERDICT_OK);
      test.set_time_ms(12);
      test.set_memory_kb(1024);
      if (!writer->Write(test)) {
        return grpc::Status::OK;
      }
    }
    if (request->after_event_seq() < 3) {
      cms::v1::JudgeEvent finished =
          write_event(3, cms::v1::JUDGE_EVENT_KIND_RUN_FINISHED, *request);
      finished.set_verdict(cms::v1::VERDICT_OK);
      finished.set_total_score(100.0);
      finished.set_max_score(100.0);
      writer->Write(finished);
    }
    return grpc::Status::OK;
  }

  std::string last_task_id() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_task_id_;
  }
  std::int32_t last_task_version() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_task_version_;
  }
  int last_language() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_language_;
  }
  std::string last_idempotency() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_idempotency_;
  }
  std::string last_stream_submission() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_stream_submission_;
  }
  std::string last_stream_run() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_stream_run_;
  }
  std::int64_t last_stream_after() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_stream_after_;
  }
  int stream_calls() {
    std::lock_guard<std::mutex> lock(mutex_);
    return stream_calls_;
  }
  int slow_cancels() {
    std::lock_guard<std::mutex> lock(mutex_);
    return slow_cancels_;
  }
  cms::crypto::AssertionClaims last_claims() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_claims_;
  }

 private:
  std::mutex mutex_;
  std::string last_task_id_;
  std::int32_t last_task_version_{0};
  int last_language_{0};
  std::string last_idempotency_;
  std::string last_source_;
  cms::crypto::AssertionClaims last_claims_;
  std::string last_stream_submission_;
  std::string last_stream_run_;
  std::int64_t last_stream_after_{0};
  int stream_calls_{0};
  int slow_cancels_{0};
};

class StubControlService final : public cms::v1::ControlService::Service {
 public:
  grpc::Status GetActiveSnapshot(grpc::ServerContext*,
                                 const cms::v1::GetActiveSnapshotRequest*,
                                 cms::v1::GetActiveSnapshotResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      last_claims_ = call->claims;
    }
    response->set_active_version(7);
    response->set_snapshot_digest_sha256("digest");
    response->mutable_applied_at()->set_seconds(1768032000);
    auto* setting = response->add_settings();
    setting->set_key("approval.default_on");
    setting->set_value_json("true");
    setting->set_tier(cms::v1::SETTING_TIER_OPERATOR);
    auto* second = response->add_settings();
    second->set_key("known_organisations");
    second->set_value_json("\"School\"");
    second->set_tier(cms::v1::SETTING_TIER_OPERATOR);
    return grpc::Status::OK;
  }

  grpc::Status ListAuditEntries(grpc::ServerContext*, const cms::v1::ListAuditEntriesRequest*,
                                cms::v1::ListAuditEntriesResponse* response) override {
    auto call = cms::rpc::require_current_call();
    if (!call) {
      return cms::rpc::to_grpc_status(call.error());
    }
    auto* first = response->add_entries();
    first->set_seq(2);
    first->set_source_service("control");
    first->mutable_actor()->set_kind(cms::v1::ACTOR_KIND_ADMIN);
    first->mutable_actor()->set_id("admin");
    first->set_action("config.apply");
    first->set_target_kind("config");
    first->mutable_recorded_at()->set_seconds(1768032000);
    auto* second = response->add_entries();
    second->set_seq(1);
    second->set_source_service("auth");
    second->mutable_actor()->set_kind(cms::v1::ACTOR_KIND_ADMIN);
    second->mutable_actor()->set_id("admin");
    second->set_action("account.approved");
    second->set_target_kind("account");
    second->set_target_id("a-2");
    second->mutable_recorded_at()->set_seconds(1768032600);
    response->set_total(128);
    return grpc::Status::OK;
  }

  cms::crypto::AssertionClaims last_claims() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_claims_;
  }

 private:
  std::mutex mutex_;
  cms::crypto::AssertionClaims last_claims_;
};

struct RunningService {
  std::unique_ptr<cms::rpc::RpcServer> server;
  std::unique_ptr<grpc::Server> running;
  int port{0};
};

template <class Service>
RunningService start_service(const CertFixtures& certs, const std::string& name, Service& service,
                             const std::shared_ptr<cms::rpc::StaticKeySource>& keys) {
  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = name;
  config.mtls = certs.tls(name, "cms-" + name);
  config.key_source = keys;
  config.allowed_peer_sans = {"cms-gateway"};
  RunningService out;
  out.server = std::make_unique<cms::rpc::RpcServer>(config);
  out.server->register_service(&service);
  auto started = out.server->start();
  if (started.has_value()) {
    out.running = std::move(*started);
    out.port = out.server->bound_port();
  }
  return out;
}

class FakeConsumerTransport final : public cms::bus::ConsumerTransport {
 public:
  cms::Result<void> ensure_consumer(const cms::bus::PullConsumerOptions& options) override {
    std::lock_guard<std::mutex> lock(mutex_);
    last_options_ = options;
    ++ensure_calls_;
    return {};
  }

  cms::Result<std::vector<cms::bus::NatsMessage>> pull_batch(
      const cms::bus::PullConsumerOptions&) override {
    std::vector<cms::bus::NatsMessage> batch;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      batch.swap(queue_);
    }
    if (batch.empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return batch;
  }

  cms::Result<void> ack(std::string_view reply_subject) override {
    std::lock_guard<std::mutex> lock(mutex_);
    acks_.emplace_back(reply_subject);
    return {};
  }
  cms::Result<void> nak(std::string_view, std::chrono::milliseconds) override { return {}; }
  cms::Result<void> in_progress(std::string_view) override { return {}; }
  cms::Result<void> term(std::string_view) override { return {}; }

  void enqueue_judge(const std::string& topic, const std::string& submission_id,
                     const std::string& run_id, std::int64_t seq,
                     cms::v1::JudgeEventKind kind, std::int32_t ordinal,
                     cms::v1::Verdict verdict, const std::string& message = {}) {
    cms::v1::JudgeEvent event;
    event.set_job_id(run_id);
    event.set_submission_id(submission_id);
    event.set_run_id(run_id);
    event.set_event_seq(seq);
    event.set_event_kind(kind);
    event.set_test_ordinal(ordinal);
    event.set_verdict(verdict);
    event.set_time_ms(12);
    event.set_memory_kb(1024);
    event.set_message(message);
    event.set_total_score(100.0);
    event.set_max_score(100.0);
    std::string payload;
    static_cast<void>(event.SerializeToString(&payload));
    cms::bus::NatsMessage msg;
    msg.subject = topic;
    msg.reply_subject = "$JS.ACK.test";
    msg.payload.assign(payload.begin(), payload.end());
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(msg));
  }

  void enqueue_invalidation(const std::string& ns,
                            const std::vector<std::string>& keys) {
    cms::v1::CacheInvalidateEvent event;
    event.set_namespace_(ns);
    for (const std::string& key : keys) {
      event.add_keys(key);
    }
    std::string payload;
    static_cast<void>(event.SerializeToString(&payload));
    cms::bus::NatsMessage msg;
    msg.subject = "cms.control.cache.invalidate";
    msg.reply_subject = "$JS.ACK.control";
    msg.payload.assign(payload.begin(), payload.end());
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(msg));
  }

  cms::bus::PullConsumerOptions last_options() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_options_;
  }
  int ensure_calls() {
    std::lock_guard<std::mutex> lock(mutex_);
    return ensure_calls_;
  }
  std::size_t ack_count() {
    std::lock_guard<std::mutex> lock(mutex_);
    return acks_.size();
  }

 private:
  std::mutex mutex_;
  std::vector<cms::bus::NatsMessage> queue_;
  std::vector<std::string> acks_;
  cms::bus::PullConsumerOptions last_options_;
  int ensure_calls_{0};
};

std::shared_ptr<cms::gateway::TaskMetadataCache> make_memory_task_cache() {
  struct Store {
    std::mutex mutex;
    std::map<std::string, std::string> entries;
  };
  auto store = std::make_shared<Store>();
  return std::make_shared<cms::gateway::TaskMetadataCache>(
      cms::gateway::TaskMetadataCache::Store{
          .get = [store](std::string_view ns, std::string_view key) {
            static_cast<void>(ns);
            std::lock_guard<std::mutex> lock(store->mutex);
            const auto found = store->entries.find(std::string(key));
            if (found == store->entries.end()) {
              return cms::Result<std::optional<std::string>>{std::nullopt};
            }
            return cms::Result<std::optional<std::string>>{found->second};
          },
          .put = [store](std::string_view ns, std::string_view key, std::string_view value,
                         std::chrono::seconds ttl) {
            static_cast<void>(ns);
            static_cast<void>(ttl);
            std::lock_guard<std::mutex> lock(store->mutex);
            store->entries[std::string(key)] = std::string(value);
            return cms::Result<void>{};
          },
          .invalidate = [store](std::string_view ns, std::string_view key) {
            static_cast<void>(ns);
            std::lock_guard<std::mutex> lock(store->mutex);
            return cms::Result<bool>{store->entries.erase(std::string(key)) > 0};
          },
          .invalidate_namespace = [store](std::string_view ns) {
            static_cast<void>(ns);
            std::lock_guard<std::mutex> lock(store->mutex);
            const std::size_t removed = store->entries.size();
            store->entries.clear();
            return cms::Result<std::size_t>{removed};
          },
      });
}

template <class Predicate>
bool wait_until(Predicate predicate, int milliseconds) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

struct Fixture {
  CertFixtures certs;
  std::shared_ptr<MintState> mint = std::make_shared<MintState>();
  std::shared_ptr<cms::rpc::StaticKeySource> keys;
  StubAuthService auth{mint};
  StubBankService bank;
  StubClassroomService classroom;
  StubSubmissionService submission;
  StubControlService control;
  RunningService auth_srv;
  RunningService bank_srv;
  RunningService classroom_srv;
  RunningService submission_srv;
  RunningService control_srv;
  std::shared_ptr<FakeConsumerTransport> judge_transport = std::make_shared<FakeConsumerTransport>();
  std::shared_ptr<FakeConsumerTransport> control_transport =
      std::make_shared<FakeConsumerTransport>();
  std::shared_ptr<cms::gateway::TaskMetadataCache> task_cache = make_memory_task_cache();
  std::unique_ptr<cms::gateway::LiveBackend> backend;

  bool start() {
    if (sodium_init() < 0) {
      return false;
    }
    if (!certs.generate()) {
      return false;
    }
    auto keypair = cms::crypto::Ed25519Keypair::generate();
    if (!keypair) {
      return false;
    }
    mint->keypair = std::make_unique<cms::crypto::Ed25519Keypair>(std::move(*keypair));
    keys = std::make_shared<cms::rpc::StaticKeySource>();
    keys->add_keypair("k1", *mint->keypair);
    auth_srv = start_service(certs, "auth", auth, keys);
    bank_srv = start_service(certs, "bank", bank, keys);
    classroom_srv = start_service(certs, "classroom", classroom, keys);
    submission_srv = start_service(certs, "submission", submission, keys);
    control_srv = start_service(certs, "control", control, keys);
    if (auth_srv.port == 0 || bank_srv.port == 0 || classroom_srv.port == 0 ||
        submission_srv.port == 0 || control_srv.port == 0) {
      return false;
    }
    cms::gateway::LiveConfig config;
    config.auth_endpoint = "https://127.0.0.1:" + std::to_string(auth_srv.port);
    config.bank_endpoint = "https://127.0.0.1:" + std::to_string(bank_srv.port);
    config.classroom_endpoint = "https://127.0.0.1:" + std::to_string(classroom_srv.port);
    config.submission_endpoint = "https://127.0.0.1:" + std::to_string(submission_srv.port);
    config.control_endpoint = "https://127.0.0.1:" + std::to_string(control_srv.port);
    config.public_origin = "https://cms.example.org";
    config.mtls_cert_file = (certs.dir / "gateway.crt").string();
    config.mtls_key_file = (certs.dir / "gateway.key").string();
    config.mtls_ca_file = (certs.dir / "ca.crt").string();
    config.identity = "cms-gateway";
    config.assertion_issuer = "cms-auth";
    config.instance = "test";
    config.judge_transport = judge_transport;
    config.control_transport = control_transport;
    config.task_cache = task_cache;
    auto created = cms::gateway::make_live_backend(config);
    if (!created) {
      std::cerr << "make_live_backend failed: " << created.error().message << '\n';
      return false;
    }
    backend = std::move(*created);
    return true;
  }
};

SessionActor learner_actor() {
  SessionActor actor;
  actor.principal_id = "01950000-0000-7000-8000-000000000001";
  actor.display_name = "Test Learner";
  actor.kind = ActorKind::learner;
  actor.locale = "en";
  actor.csrf_token = "csrf-ok";
  actor.session_token = "sess-token";
  actor.stable_session_id = "sid-1";
  actor.capabilities = {"content:read", "submission:read"};
  return actor;
}

SessionActor admin_actor(bool step_up) {
  SessionActor actor;
  actor.principal_id = "01950000-0000-7000-8000-000000000009";
  actor.display_name = "Test Admin";
  actor.kind = ActorKind::admin;
  actor.locale = "en";
  actor.csrf_token = "csrf-ok";
  actor.session_token = "admin-session";
  actor.stable_session_id = "sid-admin";
  actor.capabilities = {"user:read", "audit:read", "settings:read", "settings:write"};
  actor.has_step_up = step_up;
  return actor;
}

SessionActor teacher_actor() {
  SessionActor actor;
  actor.principal_id = "01950000-0000-7000-8000-000000000003";
  actor.display_name = "Test Teacher";
  actor.kind = ActorKind::teacher;
  actor.locale = "en";
  actor.session_token = "teacher-token";
  actor.stable_session_id = "sid-teacher";
  actor.capabilities = {"content:read", "content:write", "submission:read", "classroom:read",
                        "classroom:manage"};
  return actor;
}

void test_config_errors() {
  cms::gateway::LiveConfig config;
  config.auth_endpoint = "http://auth:8443";
  config.bank_endpoint = "https://bank:8443";
  config.classroom_endpoint = "https://classroom:8443";
  config.submission_endpoint = "https://submission:8443";
  config.control_endpoint = "https://control:8443";
  auto bad = cms::gateway::make_live_backend(config);
  CHECK(!bad.has_value());
  if (!bad) {
    CHECK(bad.error().code == cms::ErrorCode::invalid_argument);
  }
  config.auth_endpoint = "https://auth:8443/path";
  auto path_bad = cms::gateway::make_live_backend(config);
  CHECK(!path_bad.has_value());
  config.auth_endpoint = "https://auth:8443";
  config.mtls_cert_file = "/nonexistent/cert.pem";
  config.mtls_key_file = "/nonexistent/key.pem";
  config.mtls_ca_file = "/nonexistent/ca.pem";
  auto missing_files = cms::gateway::make_live_backend(config);
  CHECK(!missing_files.has_value());
  if (!missing_files) {
    CHECK(missing_files.error().code == cms::ErrorCode::invalid_argument);
  }
}

void test_auth(Fixture& fixture) {
  auto services = fixture.backend->services();
  auto& auth = *services.auth;
  RequestContext context;
  context.is_state_changing = true;
  context.csrf_token = "csrf-ok";
  context.user_agent = "test-agent";
  context.client_ip = "127.0.0.1";

  auto session = auth.verify_session("sess-token", context).sync_wait();
  CHECK(session.has_value());
  if (session) {
    CHECK(session->principal_id == "01950000-0000-7000-8000-000000000001");
    CHECK(session->display_name == "Test Learner");
    CHECK(session->kind == ActorKind::learner);
    CHECK(session->stable_session_id == "sid-1");
    CHECK(session->session_id == "sid-1");
    CHECK(session->csrf_token.empty());
    CHECK(session->capabilities.size() == 2);
    const auto subject = cms::gateway::live_detail::subject_for(*session);
    CHECK(subject.sub == session->principal_id);
    CHECK(subject.session_id == "sid-1");
    CHECK(subject.credential_id.empty());
  }
  if (auto claims = fixture.auth.last_claims(); claims.has_value()) {
    CHECK(claims->aud == "auth");
    CHECK(claims->sub == "gateway");
    CHECK(claims->actor_kind == "service");
  }

  RequestContext bad_csrf = context;
  bad_csrf.csrf_token = "wrong";
  auto csrf = auth.verify_session("sess-token", bad_csrf).sync_wait();
  CHECK(!csrf.has_value());
  if (!csrf) {
    CHECK(csrf.error().code == cms::ErrorCode::permission_denied);
    CHECK(csrf.error().message.rfind("csrf", 0) == 0);
  }
  auto expired = auth.verify_session("expired", context).sync_wait();
  CHECK(!expired.has_value());
  if (!expired) {
    CHECK(expired.error().code == cms::ErrorCode::permission_denied);
  }
  auto rotated = auth.verify_session("rotate-me", context).sync_wait();
  CHECK(rotated.has_value());
  if (rotated) {
    CHECK(rotated->session_token == "rotated-token");
    CHECK(rotated->csrf_token == "rotated-csrf");
  }
  CHECK(fixture.auth.last_rotate_token() == "rotate-me");

  auto signed_in = auth.password_sign_in("learner@example.org", "good", context).sync_wait();
  CHECK(signed_in.has_value());
  if (signed_in) {
    CHECK(signed_in->authenticated);
    CHECK(signed_in->actor.session_token == "sess-token");
  }
  auto bad_password = auth.password_sign_in("learner@example.org", "bad", context).sync_wait();
  CHECK(bad_password.has_value() && !bad_password->authenticated);
  auto totp_required =
      auth.password_sign_in("totp@example.org", "totp-pass", context).sync_wait();
  CHECK(totp_required.has_value() && totp_required->requires_totp &&
        totp_required->challenge_id == "chal-1");
  auto totp_ok = auth.verify_totp("chal-1", "123456", context).sync_wait();
  CHECK(totp_ok.has_value() && totp_ok->authenticated &&
        totp_ok->actor.session_token == "totp-session");
  auto totp_bad = auth.verify_totp("chal-1", "000000", context).sync_wait();
  CHECK(totp_bad.has_value() && !totp_bad->authenticated);

  auto passkey = auth.passkey_challenge("learner@example.org", context).sync_wait();
  CHECK(passkey.has_value() && passkey->challenge_id == "pc-1" &&
        passkey->options_json.find("challenge") != std::string::npos);
  auto passkey_ok =
      auth.passkey_finish("{\"credential\":\"cred-ok\"}", "pc-1", context).sync_wait();
  CHECK(passkey_ok.has_value() && passkey_ok->authenticated &&
        passkey_ok->actor.session_token == "passkey-session");
  auto passkey_missing = auth.passkey_finish("{\"credential\":\"cred-ok\"}", "", context).sync_wait();
  CHECK(!passkey_missing.has_value() &&
        passkey_missing.error().code == cms::ErrorCode::invalid_argument);

  auto oidc_url = auth.oidc_authorize_url("school", context).sync_wait();
  CHECK(oidc_url.has_value() && oidc_url->find("https://idp.example.org/") == 0);
  CHECK(fixture.auth.last_redirect_uri() == "https://cms.example.org/auth/oidc/callback");
  auto oidc_ok = auth.oidc_callback("oidc-ok", "st-1", context).sync_wait();
  CHECK(oidc_ok.has_value() && oidc_ok->authenticated &&
        oidc_ok->actor.session_token == "oidc-session");
  auto oidc_bad = auth.oidc_callback("nope", "st-1", context).sync_wait();
  CHECK(oidc_bad.has_value() && !oidc_bad->authenticated);

  auto elevated = auth.step_up("sess-token", "123456", context).sync_wait();
  CHECK(elevated.has_value() && elevated->has_step_up &&
        elevated->session_token == "step-token" && elevated->csrf_token == "step-csrf");
  auto step_bad = auth.step_up("sess-token", "000000", context).sync_wait();
  CHECK(!step_bad.has_value() && step_bad.error().code == cms::ErrorCode::permission_denied);

  auto signed_out = auth.sign_out("sess-token", context).sync_wait();
  CHECK(signed_out.has_value() && *signed_out);
  CHECK(fixture.auth.last_revoked_session() == "sid-1");

  auto api = auth.verify_api_token("cmsl_pat_good").sync_wait();
  CHECK(api.has_value());
  if (api) {
    CHECK(api->principal_id == "01950000-0000-7000-8000-000000000002");
    CHECK(api->display_name == "API Learner");
    CHECK(api->locale == "th");
    CHECK(api->kind == ActorKind::learner);
    CHECK(api->stable_session_id == "api:tok-1");
    CHECK(api->credential_id == "tok-1");
    CHECK(api->session_id.empty());
    CHECK(api->capabilities.size() == 2);
    CHECK(!api->has_step_up);
    const auto subject = cms::gateway::live_detail::subject_for(*api);
    CHECK(subject.sub == api->principal_id);
    CHECK(subject.session_id.empty());
    CHECK(subject.credential_id == "tok-1");
  }
  auto api_bad = auth.verify_api_token("wrong").sync_wait();
  CHECK(!api_bad.has_value() && api_bad.error().code == cms::ErrorCode::permission_denied);
}

void test_bank(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor actor = learner_actor();
  cms::gateway::TaskQuery query;
  query.locale = "en";
  query.search = "two";
  query.cursor = "cursor-1";
  auto page = services.bank->list_tasks(actor, query).sync_wait();
  CHECK(page.has_value());
  if (page) {
    CHECK(page->total == 2);
    CHECK(page->next_cursor == "cursor-2");
    CHECK(page->items.size() == 2);
    CHECK(page->items[0].slug == "two-sum");
    CHECK(page->items[0].title == "Two Sum");
    CHECK(page->items[0].rating == 1200);
    CHECK(page->items[0].is_solved);
    CHECK(page->items[0].difficulty == "easy");
    CHECK(page->items[0].tags.size() == 1 && page->items[0].tags[0] == "arrays");
  }
  CHECK(fixture.bank.last_subject() == actor.principal_id);
  CHECK(fixture.bank.last_audience() == "bank");
  const auto caps = fixture.bank.last_caps();
  CHECK(std::find(caps.begin(), caps.end(), "content:read") != caps.end());

  auto detail = services.bank->get_task(actor, "two-sum", "en").sync_wait();
  CHECK(detail.has_value());
  if (detail) {
    CHECK(detail->slug == "two-sum");
    CHECK(detail->task_id == "task-1");
    CHECK(detail->task_version == 3);
    CHECK(detail->title == "Two Sum");
    CHECK(detail->time_limit_ms == 2000);
    CHECK(detail->memory_limit_kb == 262144);
    CHECK(detail->starter_source == "int main() {}");
    CHECK(detail->languages.size() == 2);
    CHECK(detail->examples.size() == 1 && detail->examples[0].input == "1 2\n");
    CHECK(detail->difficulty == "easy");
    CHECK(detail->rating == 1200);
  }
  auto missing = services.bank->get_task(actor, "missing", "en").sync_wait();
  CHECK(!missing.has_value() && missing.error().code == cms::ErrorCode::not_found);

  auto detail_thai = services.bank->get_task(actor, "two-sum", "th-TH").sync_wait();
  CHECK(detail_thai.has_value() && detail_thai->title == "Two Sum TH" &&
        detail_thai->locale == "th");
  auto preview = services.bank->preview_statement(actor, "x^2", "th").sync_wait();
  CHECK(preview.has_value());
  if (preview) {
    CHECK(preview->html.find("<math display=\"block\">") != std::string::npos);
    CHECK(preview->warnings.size() == 1 && preview->warnings[0] == "warning one");
  }
  CHECK(fixture.bank.last_preview_locale_tag() == "th");
}

void test_deadline_budget(Fixture& fixture) {
  SessionActor actor = learner_actor();
  actor.principal_id = "01950000-0000-7000-8000-000000000077";
  fixture.auth.set_mint_delay_ms(1000);
  auto detail = fixture.backend->services().bank->get_task(actor, "two-sum", "en").sync_wait();
  fixture.auth.set_mint_delay_ms(0);
  CHECK(detail.has_value());
  const auto budget_ms = fixture.bank.last_deadline_budget_ms();
  std::cout << "deadline budget after delayed mint: " << budget_ms << " ms\n";
  CHECK(budget_ms > 7500 && budget_ms < 9700);
}

void test_classroom(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor actor = learner_actor();
  auto classrooms = services.classroom->list_classrooms(actor).sync_wait();
  CHECK(classrooms.has_value() && classrooms->size() == 1);
  if (classrooms) {
    CHECK((*classrooms)[0].id == "class-1");
    CHECK((*classrooms)[0].name == "Algorithms 101");
    CHECK((*classrooms)[0].role == "learner");
    CHECK((*classrooms)[0].language == "en");
  }
  auto stream = services.classroom->get_stream(actor, "class-1").sync_wait();
  CHECK(stream.has_value());
  if (stream) {
    CHECK(stream->name == "Algorithms 101");
    CHECK(stream->description == "Weekly lessons and practice.");
    CHECK(stream->announcements.size() == 1);
    CHECK(stream->announcements[0].author == "Test Teacher");
    CHECK(stream->announcements[0].created_at == "2026-01-10T08:00:00Z");
  }
  auto rows = services.classroom->get_assignments(actor, "class-1").sync_wait();
  CHECK(rows.has_value() && rows->size() == 1);
  if (rows) {
    CHECK((*rows)[0].task_slug == "two-sum");
    CHECK((*rows)[0].is_submitted);
    CHECK((*rows)[0].score == 80);
    CHECK((*rows)[0].max_score == 100);
    CHECK((*rows)[0].late_policy == "penalty");
  }
  CHECK(fixture.classroom.last_principal() == actor.principal_id);
  auto people = services.classroom->get_people(actor, "class-1").sync_wait();
  CHECK(people.has_value() && people->size() == 2);
  if (people) {
    CHECK((*people)[0].role == "teacher");
    CHECK((*people)[1].is_external);
  }
  auto grades = services.classroom->get_grades(actor, "class-1").sync_wait();
  CHECK(grades.has_value() && grades->size() == 1);
  if (grades) {
    CHECK((*grades)[0].student == "Test Learner");
    CHECK((*grades)[0].assignment == "Sorting practice");
    CHECK((*grades)[0].score == 80 && (*grades)[0].max_score == 100);
    CHECK((*grades)[0].percent == 80);
  }
  auto similarity = services.classroom->get_similarity(actor, "class-1").sync_wait();
  CHECK(similarity.has_value() && similarity->size() == 1);
  if (similarity) {
    CHECK((*similarity)[0].left_submission == "sub-1");
    CHECK((*similarity)[0].score > 0.9 && (*similarity)[0].method == "winnowing");
  }
  auto posted =
      services.classroom->post_announcement(actor, "class-1", "Hello", "<p>Body</p>", "idem-1")
          .sync_wait();
  CHECK(posted.has_value());
  if (posted) {
    CHECK(posted->id == "ann-9");
    CHECK(posted->created_at == "2026-01-11T08:00:00Z");
  }
  CHECK(fixture.classroom.last_announcement_idempotency() == actor.principal_id + ":idem-1");
  auto unsafe =
      services.classroom->post_announcement(actor, "class-1", "Hello", "<script>x</script>", "")
          .sync_wait();
  CHECK(!unsafe.has_value() && unsafe.error().code == cms::ErrorCode::invalid_argument);
}

void test_submission(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor actor = learner_actor();
  const int bank_calls_before = fixture.bank.get_task_calls();
  auto accepted =
      services.submission->create_submission(actor, "two-sum", "cpp", "int main(){}", "idem-sub")
          .sync_wait();
  CHECK(fixture.bank.get_task_calls() == bank_calls_before);
  CHECK(accepted.has_value());
  if (accepted) {
    CHECK(accepted->submission_id == "sub-42");
    CHECK(accepted->run_id == "run-42");
    CHECK(accepted->stream_topic == "cms.judge.events.submission.run-42");
  }
  CHECK(fixture.submission.last_task_id() == "task-1");
  CHECK(fixture.submission.last_task_version() == 3);
  CHECK(fixture.submission.last_language() == cms::v1::LANGUAGE_ID_CPP17);
  CHECK(fixture.submission.last_idempotency() == actor.principal_id + ":idem-sub");
  const std::vector<std::pair<std::string, cms::v1::LanguageId>> languages = {
      {"cpp20", cms::v1::LANGUAGE_ID_CPP20},
      {"cpp23", cms::v1::LANGUAGE_ID_CPP23},
      {"cpp11", cms::v1::LANGUAGE_ID_CPP11},
      {"cpp14", cms::v1::LANGUAGE_ID_CPP14},
      {"c17", cms::v1::LANGUAGE_ID_C17},
      {"python3_cpython", cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON},
      {"python3_pypy", cms::v1::LANGUAGE_ID_PYTHON3_PYPY},
      {"java_lts", cms::v1::LANGUAGE_ID_JAVA_LTS},
      {"rust", cms::v1::LANGUAGE_ID_RUST}};
  for (const auto& [token, expected] : languages) {
    auto accepted_language =
        services.submission->create_submission(actor, "two-sum", token, "int main(){}", "")
            .sync_wait();
    CHECK(accepted_language.has_value());
    CHECK(fixture.submission.last_language() == expected);
  }
  auto submission_claims = fixture.submission.last_claims();
  CHECK(submission_claims.sub == actor.principal_id);
  CHECK(submission_claims.aud == "submission");
  auto bad_language =
      services.submission->create_submission(actor, "two-sum", "cobol", "x", "").sync_wait();
  CHECK(!bad_language.has_value() &&
        bad_language.error().code == cms::ErrorCode::invalid_argument);
  auto missing_task =
      services.submission->create_submission(actor, "missing", "cpp", "x", "").sync_wait();
  CHECK(!missing_task.has_value() && missing_task.error().code == cms::ErrorCode::not_found);

  auto status = services.submission->get_submission(actor, "sub-42").sync_wait();
  CHECK(status.has_value());
  if (status) {
    CHECK(status->submission_id == "sub-42");
    CHECK(status->run_id == "run-42");
    CHECK(status->state == "finished");
    CHECK(status->verdict == "ok");
    CHECK(status->score == 100 && status->max_score == 100);
    CHECK(status->stream_topic == "cms.judge.events.submission.run-42");
    CHECK(status->last_seq == 2);
    CHECK(status->tests.size() == 2);
    CHECK(status->tests[0].index == 1 && status->tests[0].verdict == "ok");
  }
  auto missing_sub = services.submission->get_submission(actor, "nope").sync_wait();
  CHECK(!missing_sub.has_value() && missing_sub.error().code == cms::ErrorCode::not_found);
}

class RecordingSink final : public cms::gateway::SseSink {
 public:
  bool send(std::string_view frame) override {
    std::lock_guard<std::mutex> lock(mutex_);
    frames.emplace_back(frame);
    return true;
  }
  void close() override {}
  std::vector<std::string> snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return frames;
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> frames;
};

bool wait_for_frames(RecordingSink& sink, std::size_t count, int milliseconds) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
  while (std::chrono::steady_clock::now() < deadline) {
    if (sink.snapshot().size() >= count) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return sink.snapshot().size() >= count;
}

void test_judge_stream_bridge(Fixture& fixture) {
  auto source = fixture.backend->judge_source();
  CHECK(wait_until([&]() { return fixture.judge_transport->ensure_calls() >= 1; }, 3000));
  const auto options = fixture.judge_transport->last_options();
  CHECK(options.stream == "CMS_JUDGE_EVENTS");
  CHECK(options.durable == "judge-events-gateway-test");
  CHECK(options.filter_subject == "cms.judge.events.submission.>");
  CHECK(options.deliver_policy == "new");

  cms::gateway::JudgeStreamHub hub;
  cms::gateway::JudgeEventBridge bridge(hub, source);
  auto student_sink = std::make_shared<RecordingSink>();
  auto teacher_sink = std::make_shared<RecordingSink>();
  const std::string topic = "cms.judge.events.submission.run-42";
  auto student_stream = hub.subscribe("student-session", topic, student_sink, 0, 0);
  auto teacher_stream = hub.subscribe("teacher-session", topic, teacher_sink, 0, 1);
  CHECK(student_stream.has_value() && teacher_stream.has_value());
  bridge.watch(topic, "sub-42", learner_actor(), 0);
  fixture.judge_transport->enqueue_judge(topic, "sub-42", "run-42", 1,
                                         cms::v1::JUDGE_EVENT_KIND_COMPILING, 0,
                                         cms::v1::VERDICT_UNSPECIFIED);
  fixture.judge_transport->enqueue_judge(topic, "sub-42", "run-42", 2,
                                         cms::v1::JUDGE_EVENT_KIND_TEST_FINISHED, 1,
                                         cms::v1::VERDICT_OK);
  fixture.judge_transport->enqueue_judge(topic, "sub-42", "run-42", 3,
                                         cms::v1::JUDGE_EVENT_KIND_RUN_FINISHED, 0,
                                         cms::v1::VERDICT_OK);
  CHECK(wait_for_frames(*student_sink, 3, 3000));
  CHECK(wait_for_frames(*teacher_sink, 2, 3000));
  const auto frames = student_sink->snapshot();
  if (frames.size() >= 3) {
    CHECK(frames[0].find("event: compiling") != std::string::npos);
    CHECK(frames[1].find("event: test") != std::string::npos);
    CHECK(frames[1].find("id: run-42:2") != std::string::npos);
    CHECK(frames[1].find("\"verdict\":\"ok\"") != std::string::npos);
    CHECK(frames[2].find("event: run") != std::string::npos);
    CHECK(frames[2].find("\"run_state\":\"finished\"") != std::string::npos);
  }
  const auto teacher_frames = teacher_sink->snapshot();
  CHECK(teacher_frames.size() == 2 &&
        teacher_frames[0].find("id: run-42:2") != std::string::npos &&
        teacher_frames[1].find("id: run-42:3") != std::string::npos);
  CHECK(wait_until([&]() { return fixture.judge_transport->ack_count() >= 3; }, 2000));

  auto rejoin_sink = std::make_shared<RecordingSink>();
  auto rejoin_stream = hub.subscribe("rejoin-session", topic, rejoin_sink, 0, 1);
  CHECK(rejoin_stream.has_value());
  bridge.watch(topic, "sub-42", learner_actor(), 1);
  CHECK(wait_for_frames(*rejoin_sink, 2, 2000));
  const auto rejoin_frames = rejoin_sink->snapshot();
  if (rejoin_frames.size() >= 2) {
    CHECK(rejoin_frames[0].find("id: run-42:2") != std::string::npos);
    CHECK(rejoin_frames[1].find("id: run-42:3") != std::string::npos);
  }
  hub.unsubscribe(*student_stream);
  hub.unsubscribe(*teacher_stream);
  hub.unsubscribe(*rejoin_stream);
  bridge.tick();
  CHECK(hub.active_streams() == 0);
}

void test_control_invalidation(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor actor = learner_actor();
  CHECK(wait_until([&]() { return fixture.control_transport->ensure_calls() >= 1; }, 3000));
  const auto options = fixture.control_transport->last_options();
  CHECK(options.stream == "CMS_CONTROL_EVENTS");
  CHECK(options.durable == "service-config-watcher-gateway-test");
  CHECK(options.filter_subject == "cms.control.cache.invalidate");
  CHECK(fixture.task_cache->find("two-sum").has_value());
  fixture.control_transport->enqueue_invalidation("bank.task", {"two-sum"});
  CHECK(wait_until([&]() { return !fixture.task_cache->find("two-sum").has_value(); }, 3000));
  const int before = fixture.bank.get_task_calls();
  auto accepted =
      services.submission->create_submission(actor, "two-sum", "cpp", "int main(){}", "after-inv")
          .sync_wait();
  CHECK(accepted.has_value());
  CHECK(fixture.bank.get_task_calls() == before + 1);
}

void test_stream_teardown(Fixture& fixture) {
  cms::gateway::JudgeStreamHub hub;
  auto source = fixture.backend->judge_source();
  cms::gateway::JudgeEventBridge bridge(hub, source);
  auto sink = std::make_shared<RecordingSink>();
  const std::string topic = "cms.judge.events.submission.run-slow";
  auto subscribed = hub.subscribe("session-key", topic, sink, 0);
  CHECK(subscribed.has_value());
  bridge.watch(topic, "sub-slow", learner_actor(), 0);
  fixture.judge_transport->enqueue_judge(topic, "sub-slow", "run-slow", 1,
                                         cms::v1::JUDGE_EVENT_KIND_TEST_FINISHED, 1,
                                         cms::v1::VERDICT_OK);
  CHECK(wait_for_frames(*sink, 1, 3000));
  hub.unsubscribe(*subscribed);
  const auto started = std::chrono::steady_clock::now();
  bridge.tick();
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  CHECK(elapsed < 200);
  bridge.tick();
  CHECK(hub.active_streams() == 0);
}

void test_teacher_kind(Fixture& fixture) {
  auto services = fixture.backend->services();
  cms::gateway::RequestContext context;
  context.is_state_changing = false;
  auto session = services.auth->verify_session("teacher-token", context).sync_wait();
  CHECK(session.has_value());
  if (session) {
    CHECK(session->kind == ActorKind::teacher);
    CHECK(session->principal_id == "01950000-0000-7000-8000-000000000003");
    CHECK(session->stable_session_id == "sid-teacher");
    CHECK(session->session_id == "sid-teacher");
    CHECK(session->capabilities.size() == 7);
    const auto subject = cms::gateway::live_detail::subject_for(*session);
    CHECK(subject.session_id == "sid-teacher");
    CHECK(subject.credential_id.empty());
    auto classrooms = services.classroom->list_classrooms(*session).sync_wait();
    CHECK(classrooms.has_value());
    const auto claims = fixture.classroom.last_claims();
    CHECK(claims.actor_kind == "teacher");
    CHECK(claims.sub == session->principal_id);
    CHECK(claims.aud == "classroom");
    const bool has_manage =
        std::find(claims.caps.begin(), claims.caps.end(), "classroom:manage") != claims.caps.end();
    const bool has_write =
        std::find(claims.caps.begin(), claims.caps.end(), "content:write") != claims.caps.end();
    CHECK(has_manage && has_write);
    const bool leaked_settings =
        std::find(claims.caps.begin(), claims.caps.end(), "settings:write") != claims.caps.end();
    const bool leaked_audit =
        std::find(claims.caps.begin(), claims.caps.end(), "audit:read") != claims.caps.end();
    CHECK(!leaked_settings && !leaked_audit);
  }
  auto grades = services.classroom->get_grades(teacher_actor(), "class-1").sync_wait();
  CHECK(grades.has_value());
  CHECK(fixture.classroom.last_claims().actor_kind == "teacher");
}

void test_worker_cancel(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor actor = learner_actor();
  auto token = std::make_shared<cms::gateway::CancelToken>();
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> had_value{false};
  cms::gateway::WorkerPool pool(1, std::chrono::milliseconds(400));
  CHECK(pool.submit(
      [&]() {
        started.store(true);
        auto result = services.bank->get_task(actor, "slow", "en").sync_wait();
        had_value.store(result.has_value());
        finished.store(true);
      },
      token));
  for (int attempt = 0; attempt < 100 && !started.load(); ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  const auto stop_started = std::chrono::steady_clock::now();
  pool.stop();
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - stop_started)
                           .count();
  std::cout << "gRPC in-flight cancel stop took " << elapsed << " ms\n";
  CHECK(elapsed < 350);
  CHECK(finished.load());
  CHECK(!had_value.load());
}

void test_admin(Fixture& fixture) {
  auto services = fixture.backend->services();
  const SessionActor admin = admin_actor(true);
  auto overview = services.admin->overview(admin).sync_wait();
  CHECK(overview.has_value());
  if (overview) {
    CHECK(overview->pending_accounts == 2);
    CHECK(overview->active_accounts == 7);
    CHECK(overview->config_version == 7);
    CHECK(overview->audit_rows == 128);
    CHECK(overview->services.size() == 5);
    bool auth_ok = false;
    bool control_ok = false;
    bool bank_ok = false;
    for (const auto& [name, state] : overview->services) {
      if (name == "auth" && state == "ok") {
        auth_ok = true;
      }
      if (name == "control" && state == "ok") {
        control_ok = true;
      }
      if (name == "bank" && state == "ok") {
        bank_ok = true;
      }
    }
    CHECK(auth_ok && control_ok && bank_ok);
  }
  const auto control_claims = fixture.control.last_claims();
  CHECK(control_claims.aud == "control");
  CHECK(control_claims.sub == admin.principal_id);
  CHECK(control_claims.actor_kind == "admin");
  CHECK(std::find(control_claims.caps.begin(), control_claims.caps.end(), "audit:read") !=
        control_claims.caps.end());

  auto accounts = services.admin->accounts(admin).sync_wait();
  CHECK(accounts.has_value() && accounts->size() == 2);
  if (accounts) {
    CHECK((*accounts)[0].role == "admin");
    CHECK((*accounts)[0].status == "active");
    CHECK((*accounts)[0].organisation == "School");
    CHECK((*accounts)[1].role == "teacher");
    CHECK((*accounts)[1].status == "pending_approval");
    CHECK((*accounts)[1].is_external);
  }
  auto settings = services.admin->settings(admin).sync_wait();
  CHECK(settings.has_value() && settings->size() == 2);
  if (settings) {
    CHECK((*settings)[0].key == "approval.default_on");
    CHECK((*settings)[0].value == "true");
    CHECK((*settings)[0].version == 7);
  }
  auto audit = services.admin->audit(admin, 50).sync_wait();
  CHECK(audit.has_value() && audit->size() == 2);
  if (audit) {
    CHECK((*audit)[0].id == "2");
    CHECK((*audit)[0].actor == "admin");
    CHECK((*audit)[0].target == "config");
    CHECK((*audit)[0].at == "2026-01-10T08:00:00Z");
    CHECK((*audit)[1].target == "a-2");
  }
  const SessionActor no_step = admin_actor(false);
  auto denied = services.admin->overview(no_step).sync_wait();
  CHECK(!denied.has_value() && denied.error().code == cms::ErrorCode::permission_denied);
}

}  // namespace

int main() {
  test_config_errors();
  Fixture fixture;
  if (!fixture.start()) {
    std::cerr << "FAIL: live fixture failed to start\n";
    return 1;
  }
  test_auth(fixture);
  test_bank(fixture);
  test_deadline_budget(fixture);
  test_classroom(fixture);
  test_submission(fixture);
  test_judge_stream_bridge(fixture);
  test_stream_teardown(fixture);
  test_control_invalidation(fixture);
  test_teacher_kind(fixture);
  test_admin(fixture);
  test_worker_cancel(fixture);
  if (g_failures != 0) {
    std::cerr << g_failures << " gateway live assertion(s) failed\n";
    return 1;
  }
  std::cout << "gateway live assertions passed\n";
  return 0;
}
