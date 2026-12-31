#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace {

class FakeAuthRateLimitBackend final : public cms::auth::AuthRateLimitBackend {
 public:
  auto check(std::string_view bucket_key, std::int64_t max_requests,
             std::chrono::milliseconds window) -> cms::Result<cms::cache::RateLimitResult> override {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    auto& hits = hits_[std::string{bucket_key}];
    while (!hits.empty() && now - hits.front() >= window) {
      hits.pop_front();
    }
    hits.push_back(now);
    const auto count = static_cast<std::int64_t>(hits.size());
    std::int64_t retry_ms = 0;
    if (count > max_requests) {
      const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(now - hits.front());
      retry_ms = std::max<std::int64_t>(1, window.count() - waited.count());
    }
    return cms::cache::RateLimitResult{
        .allowed = count <= max_requests,
        .current_count = count,
        .limit = max_requests,
        .retry_after_ms = retry_ms,
    };
  }

 private:
  std::mutex mutex_;
  std::unordered_map<std::string, std::deque<std::chrono::steady_clock::time_point>> hits_;
};

auto mint_assertion_with(const cms::auth::UnsealedSigningKey& key, const std::string& subject_id,
                         std::string_view actor_kind, std::initializer_list<std::string_view> caps,
                         std::int64_t step_up_exp = -1,
                         std::string_view auth_method = "auto")
    -> std::string {
  const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
  auto jti = cms::auth::generate_uuid_v7();
  assert(jti.has_value());
  cms::crypto::AssertionClaims claims;
  claims.iss = "cms-auth";
  claims.aud = "auth";
  claims.sub = subject_id;
  claims.actor_kind = std::string(actor_kind);
  for (const auto cap : caps) {
    claims.caps.emplace_back(cap);
  }
  claims.iat = now;
  claims.exp = now + 120;
  claims.jti = *jti;
  claims.peer_san = "cms-gateway";
  claims.kid = key.kid;
  claims.step_up_exp =
      step_up_exp < 0 ? (actor_kind == "admin" ? now + 120 : 0) : step_up_exp;
  if (auth_method == "auto") {
    claims.auth_method = actor_kind == "admin" ? "session:test" : "";
  } else {
    claims.auth_method = std::string(auth_method);
  }
  auto token = cms::crypto::mint_assertion(key.keypair, claims);
  assert(token.has_value());
  return *token;
}

auto mint_test_assertion(const cms::auth::UnsealedSigningKey& key, const std::string& subject_id)
    -> std::string {
  return mint_assertion_with(key, subject_id, "admin", {"user:read", "content:read"});
}

void attach_metadata(grpc::ClientContext& context, const std::string& assertion) {
  context.AddMetadata("x-cms-assertion", assertion);
  context.AddMetadata("x-request-id", "req-auth-grpc-test");
  context.AddMetadata("traceparent",
                      "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
}

}  // namespace

void run_grpc_tests(const std::shared_ptr<cms::db::PgPool>& pool,
                    cms::auth::AuthServiceConfig& config, const std::string& principal_id,
                    const std::string& email) {
  CertFixtures certs;
  if (!certs.generate()) {
    expect(false, "generate OpenSSL test certs for mTLS gRPC test");
    return;
  }
  auto grpc_suffix = cms::auth::generate_uuid_v7();
  assert(grpc_suffix.has_value());
  const std::string grpc_email = "grpc-" + *grpc_suffix + "@school.ac.th";
  const std::string grpc_principal = insert_principal(*pool, grpc_email, "correct-horse-battery");
  assert(!grpc_principal.empty());
  auto conn = pool->acquire();
  assert(conn.has_value());
  auto tx = cms::db::PgTransaction::begin(*conn);
  assert(tx.has_value());
  auto key = cms::auth::ensure_signing_key(*tx, config.sealer, config.flow.signing_kid);
  assert(key.has_value());
  assert(tx->commit().has_value());
  const std::string assertion = mint_test_assertion(*key, principal_id);

  cms::auth::AuthServiceConfig server_config = config;
  cms::rpc::RpcServerConfig server_rpc_config;
  server_rpc_config.listen_addr = "127.0.0.1:0";
  server_rpc_config.service_name = "auth";
  server_rpc_config.mtls = certs.tls("srv", "cms-auth");
  server_rpc_config.assertion_issuer = "cms-auth";
  server_rpc_config.allowed_peer_sans = server_config.allowed_peer_sans;
  server_rpc_config.key_source = std::make_shared<cms::auth::DbAssertionKeySource>(pool);
  auto rate_limit_backend = std::make_shared<FakeAuthRateLimitBackend>();
  cms::auth::AuthGrpcService service(server_config, pool, nullptr, rate_limit_backend);
  cms::rpc::RpcServer server(server_rpc_config);
  server.register_service(&service);
  auto running = server.start();
  expect(running.has_value(), "start in-process mTLS AuthService gRPC server");
  if (!running) {
    return;
  }
  cms::rpc::ChannelConfig channel_config;
  channel_config.target = "127.0.0.1:" + std::to_string(server.bound_port());
  channel_config.mtls = certs.tls("gw", "cms-gateway");
  channel_config.expected_peer_san = "cms-auth";
  channel_config.target_service = "auth";
  auto channel = cms::rpc::make_channel(channel_config);
  expect(channel.has_value(), "build mTLS gRPC client channel");
  if (!channel) {
    (*running)->Shutdown();
    return;
  }
  auto stub = cms::v1::AuthService::NewStub(*channel);

  {
    grpc::ClientContext context;
    cms::v1::GetJwksRequest request;
    cms::v1::GetJwksResponse response;
    const grpc::Status status = stub->GetJwks(&context, request, &response);
    expect(status.ok() && response.jwks_json().find(key->kid) != std::string::npos,
           "gRPC GetJwks is exempt and returns active JWKS");
  }
  {
    cms::rpc::ChannelConfig bank_channel_config;
    bank_channel_config.target = "127.0.0.1:" + std::to_string(server.bound_port());
    bank_channel_config.mtls = certs.tls("bank", "cms-bank");
    bank_channel_config.expected_peer_san = "cms-auth";
    bank_channel_config.target_service = "auth";
    auto bank_channel = cms::rpc::make_channel(bank_channel_config);
    expect(bank_channel.has_value(), "build cms-bank mTLS channel to auth");
    if (bank_channel) {
      auto bank_stub = cms::v1::AuthService::NewStub(*bank_channel);
      grpc::ClientContext jwks_context;
      cms::v1::GetJwksRequest jwks_request;
      cms::v1::GetJwksResponse jwks_response;
      const grpc::Status jwks_status =
          bank_stub->GetJwks(&jwks_context, jwks_request, &jwks_response);
      expect(jwks_status.ok() &&
                 jwks_response.jwks_json().find(key->kid) != std::string::npos,
             "gRPC GetJwks from cms-bank peer is allowed and returns active JWKS");
      grpc::ClientContext mint_context;
      cms::v1::MintServiceAssertionRequest mint_request;
      mint_request.set_target_service("bank");
      mint_request.set_ttl_seconds(60);
      mint_request.mutable_subject()->set_kind(cms::v1::ACTOR_KIND_LEARNER);
      mint_request.mutable_subject()->set_id(principal_id);
      mint_request.mutable_subject()->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
      cms::v1::MintServiceAssertionResponse mint_response;
      const grpc::Status mint_status =
          bank_stub->MintServiceAssertion(&mint_context, mint_request, &mint_response);
      expect(mint_status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
                 mint_status.error_message().find("not allowed to mint") != std::string::npos,
             "gRPC MintServiceAssertion from cms-bank peer is denied");
    }
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::ResolvePrincipalRequest request;
    request.set_principal_id(principal_id);
    cms::v1::ResolvePrincipalResponse response;
    const grpc::Status status = stub->ResolvePrincipal(&context, request, &response);
    expect(status.ok() && response.email() == email &&
               response.actor().id() == principal_id,
           "gRPC ResolvePrincipal with verified assertion returns principal");
  }
  {
    grpc::ClientContext context;
    cms::v1::ResolvePrincipalRequest request;
    request.set_principal_id(principal_id);
    cms::v1::ResolvePrincipalResponse response;
    const grpc::Status status = stub->ResolvePrincipal(&context, request, &response);
    expect(!status.ok(), "gRPC ResolvePrincipal rejects missing assertion metadata");
  }
  std::string session_token;
  std::string csrf_token;
  std::string session_id;
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::CreateBrowserSessionRequest request;
    request.set_email(grpc_email);
    request.set_password("correct-horse-battery");
    request.set_user_agent("GrpcTest/1.0");
    request.set_client_ip("192.0.2.40");
    request.set_idempotency_key("grpc-login-" + grpc_principal);
    cms::v1::CreateBrowserSessionResponse response;
    const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
    if (!status.ok()) {
      std::cerr << "CreateBrowserSession gRPC error: " << static_cast<int>(status.error_code())
                << " " << status.error_message() << '\n';
    }
    expect(status.ok() && !response.opaque_session_token().empty() &&
               !response.session().session_id().empty() &&
               response.session().actor().id() == grpc_principal &&
               response.session().display_name() == "Test Learner",
           "gRPC CreateBrowserSession issues session with filled SessionContext");
    session_token = response.opaque_session_token();
    csrf_token = response.csrf_token();
    session_id = response.session().session_id();
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::VerifyBrowserSessionRequest request;
    request.set_opaque_session_token(session_token);
    request.set_csrf_token(csrf_token);
    request.set_sec_fetch_site("same-origin");
    request.set_is_state_changing(true);
    request.set_target_service("bank");
    cms::v1::VerifyBrowserSessionResponse response;
    const grpc::Status status = stub->VerifyBrowserSession(&context, request, &response);
    if (!status.ok()) {
      std::cerr << "VerifyBrowserSession gRPC error: " << static_cast<int>(status.error_code())
                << " " << status.error_message() << '\n';
    }
    expect(status.ok() && response.valid() && response.display_name() == "Test Learner" &&
               !response.paseto_assertion().empty(),
           "gRPC VerifyBrowserSession validates issued session and mints session-bound assertion");
    if (status.ok() && !response.paseto_assertion().empty()) {
      cms::crypto::VerifyAssertionOptions options{"bank", "cms-gateway", "cms-auth", 0, 5, 300, ""};
      options.now_epoch_seconds = static_cast<std::int64_t>(std::time(nullptr));
      auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                    response.paseto_assertion(), options);
      expect(verified.has_value() && verified->sub == grpc_principal &&
                 verified->step_up_exp == 0 &&
                 verified->auth_method == "session:" + session_id &&
                 verified->actor_kind == "learner",
             "VerifyBrowserSession assertion binds session id and zero step-up");
    }
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::MintServiceAssertionRequest request;
    request.set_target_service("bank");
    request.set_ttl_seconds(60);
    request.mutable_subject()->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    request.mutable_subject()->set_id(grpc_principal);
    request.mutable_subject()->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
    request.set_session_id(session_id);
    cms::v1::MintServiceAssertionResponse response;
    const grpc::Status status = stub->MintServiceAssertion(&context, request, &response);
    if (!status.ok()) {
      std::cerr << "MintServiceAssertion gRPC error: " << static_cast<int>(status.error_code())
                << " " << status.error_message() << '\n';
    }
    expect(status.ok() && !response.paseto_assertion().empty(),
           "gRPC MintServiceAssertion issues assertion for cms-gateway caller");
    if (status.ok()) {
      cms::crypto::VerifyAssertionOptions options{"bank", "cms-gateway", "cms-auth", 0, 5, 300, ""};
      options.now_epoch_seconds = response.expires_at().seconds() - 30;
      auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                    response.paseto_assertion(), options);
      expect(verified.has_value() && verified->aud == "bank" &&
                 verified->peer_san == "cms-gateway" &&
                 verified->sub == grpc_principal &&
                 verified->auth_method == "session:" + session_id &&
                 verified->step_up_exp == 0,
             "gRPC MintServiceAssertion result is session-bound with raw SAN and bare aud");
    }
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::MintServiceAssertionRequest request;
    request.set_target_service("bank");
    request.mutable_subject()->set_kind(cms::v1::ACTOR_KIND_LEARNER);
    request.mutable_subject()->set_id(principal_id);
    request.mutable_subject()->add_capabilities(cms::v1::CAPABILITY_CONTENT_READ);
    cms::v1::MintServiceAssertionResponse response;
    const grpc::Status status = stub->MintServiceAssertion(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               status.error_message().find("session_id") != std::string::npos,
           "gRPC MintServiceAssertion rejects a human subject without live session or credential");
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::CreatePersonalAccessTokenRequest request;
    request.set_label("grpc-pat");
    request.set_idempotency_key("grpc-pat-" + principal_id);
    request.add_scopes(cms::v1::CAPABILITY_CONTENT_READ);
    request.mutable_expires_at()->set_seconds(
        static_cast<std::int64_t>(std::time(nullptr)) + 3600);
    cms::v1::CreatePersonalAccessTokenResponse response;
    const grpc::Status status = stub->CreatePersonalAccessToken(&context, request, &response);
    expect(status.ok() && !response.plaintext_token().empty() &&
               response.token_id() == response.token_id(),
           "gRPC CreatePersonalAccessToken issues PAT for assertion subject");
    if (status.ok()) {
      grpc::ClientContext introspect_context;
      attach_metadata(introspect_context, assertion);
      cms::v1::IntrospectApiCredentialRequest introspect_request;
      introspect_request.set_bearer_token(response.plaintext_token());
      introspect_request.set_target_service("bank");
      cms::v1::IntrospectApiCredentialResponse introspect_response;
      const grpc::Status introspect_status =
          stub->IntrospectApiCredential(&introspect_context, introspect_request,
                                        &introspect_response);
      expect(introspect_status.ok() && introspect_response.active() &&
                 introspect_response.actor().id() == principal_id &&
                 !introspect_response.paseto_assertion().empty(),
             "gRPC IntrospectApiCredential validates issued PAT and mints credential assertion");
      if (introspect_status.ok() && !introspect_response.paseto_assertion().empty()) {
        cms::crypto::VerifyAssertionOptions options{"bank", "cms-gateway", "cms-auth", 0, 5, 300,
                                                    ""};
        options.now_epoch_seconds = static_cast<std::int64_t>(std::time(nullptr));
        auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                      introspect_response.paseto_assertion(),
                                                      options);
        expect(verified.has_value() && verified->step_up_exp == 0 &&
                   verified->auth_method == "credential:" + response.token_id(),
               "IntrospectApiCredential assertion binds credential id and zero step-up");
      }
    }
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::GetAccountStatsRequest request;
    cms::v1::GetAccountStatsResponse response;
    const grpc::Status status = stub->GetAccountStats(&context, request, &response);
    expect(status.ok() && response.total_count() >= 1,
           "gRPC GetAccountStats returns counts for admin assertion");
  }
  {
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::MintServiceAssertionRequest request;
    request.set_target_service("auth");
    request.mutable_subject()->set_kind(cms::v1::ACTOR_KIND_SERVICE);
    request.mutable_subject()->set_id("cms-submission");
    cms::v1::MintServiceAssertionResponse response;
    const grpc::Status status = stub->MintServiceAssertion(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "gRPC MintServiceAssertion rejects an out-of-scope service subject for the gateway");
  }
  {
    const std::string admin_no_caps =
        mint_assertion_with(*key, principal_id, "admin", {"content:read"});
    grpc::ClientContext context;
    attach_metadata(context, admin_no_caps);
    cms::v1::GetAccountStatsRequest request;
    cms::v1::GetAccountStatsResponse response;
    const grpc::Status status = stub->GetAccountStats(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "gRPC GetAccountStats requires user:read even for an admin assertion");
  }
  {
    const std::string learner_self =
        mint_assertion_with(*key, grpc_principal, "learner", {"content:read"});
    grpc::ClientContext self_context;
    attach_metadata(self_context, learner_self);
    cms::v1::ResolvePrincipalRequest self_req;
    self_req.set_principal_id(grpc_principal);
    cms::v1::ResolvePrincipalResponse self_resp;
    const grpc::Status self_status = stub->ResolvePrincipal(&self_context, self_req, &self_resp);
    expect(self_status.ok() && self_resp.actor().kind() == cms::v1::ACTOR_KIND_LEARNER,
           "gRPC ResolvePrincipal allows self lookup without user:read");

    const std::string no_caps = mint_assertion_with(*key, grpc_principal, "learner", {});
    grpc::ClientContext other_context;
    attach_metadata(other_context, no_caps);
    cms::v1::ResolvePrincipalRequest other_req;
    other_req.set_principal_id(principal_id);
    cms::v1::ResolvePrincipalResponse other_resp;
    const grpc::Status other_status =
        stub->ResolvePrincipal(&other_context, other_req, &other_resp);
    expect(other_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "gRPC ResolvePrincipal denies another principal without user:read");

    const std::string reader = mint_assertion_with(*key, grpc_principal, "learner", {"user:read"});
    grpc::ClientContext reader_context;
    attach_metadata(reader_context, reader);
    cms::v1::ResolvePrincipalResponse reader_resp;
    const grpc::Status reader_status =
        stub->ResolvePrincipal(&reader_context, other_req, &reader_resp);
    expect(reader_status.ok() && reader_resp.email() == email,
           "gRPC ResolvePrincipal allows another principal with user:read");
  }
  {
    auto close_suffix = cms::auth::generate_uuid_v7();
    assert(close_suffix.has_value());
    const std::string target_email = "close-" + *close_suffix + "@school.ac.th";
    const std::string target_id = insert_principal(*pool, target_email, "correct-horse-battery");
    expect(!target_id.empty(), "insert target principal for CloseAccount gRPC tests");
    const std::string admin_no_caps =
        mint_assertion_with(*key, grpc_principal, "admin", {"content:read"});
    const std::string close_key = "close-ok-" + target_id;
    {
      grpc::ClientContext context;
      attach_metadata(context, admin_no_caps);
      cms::v1::CloseAccountRequest request;
      request.set_principal_id(target_id);
      request.set_reason("test close");
      request.set_idempotency_key(close_key);
      cms::v1::CloseAccountResponse response;
      const grpc::Status status = stub->CloseAccount(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "gRPC CloseAccount denies another principal without user:write");
    }
    const std::string writer =
        mint_assertion_with(*key, grpc_principal, "admin", {"user:write", "content:read"});
    const std::string writer_expired = mint_assertion_with(
        *key, grpc_principal, "admin", {"user:write", "content:read"},
        static_cast<std::int64_t>(std::time(nullptr)) - 5, "session:test");
    const std::string writer_missing = mint_assertion_with(
        *key, grpc_principal, "admin", {"user:write", "content:read"}, 0, "session:test");
    {
      auto exp_suffix = cms::auth::generate_uuid_v7();
      assert(exp_suffix.has_value());
      const std::string exp_id =
          insert_principal(*pool, "exp-" + *exp_suffix + "@school.ac.th", "correct-horse-battery");
      grpc::ClientContext exp_context;
      attach_metadata(exp_context, writer_expired);
      cms::v1::CloseAccountRequest exp_request;
      exp_request.set_principal_id(exp_id);
      exp_request.set_reason("expired step-up");
      exp_request.set_idempotency_key("close-expired-" + exp_id);
      cms::v1::CloseAccountResponse exp_response;
      const grpc::Status exp_status =
          stub->CloseAccount(&exp_context, exp_request, &exp_response);
      expect(exp_status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
                 exp_status.error_message().find("step_up_exp") != std::string::npos,
             "gRPC CloseAccount rejects expired step_up_exp");
      grpc::ClientContext miss_context;
      attach_metadata(miss_context, writer_missing);
      exp_request.set_idempotency_key("close-missing-" + exp_id);
      cms::v1::CloseAccountResponse miss_response;
      const grpc::Status miss_status =
          stub->CloseAccount(&miss_context, exp_request, &miss_response);
      expect(miss_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "gRPC CloseAccount rejects missing step_up_exp");
    }
    std::int64_t first_closed_at = 0;
    {
      grpc::ClientContext context;
      attach_metadata(context, writer);
      cms::v1::CloseAccountRequest request;
      request.set_principal_id(target_id);
      request.set_reason("test close");
      request.set_idempotency_key(close_key);
      cms::v1::CloseAccountResponse response;
      const grpc::Status status = stub->CloseAccount(&context, request, &response);
      expect(status.ok() && response.closed() && response.closed_at().seconds() > 0,
             "gRPC CloseAccount closes another principal with user:write step-up");
      first_closed_at = response.closed_at().seconds();
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, writer);
      cms::v1::CloseAccountRequest request;
      request.set_principal_id(target_id);
      request.set_reason("test close");
      request.set_idempotency_key(close_key);
      cms::v1::CloseAccountResponse response;
      const grpc::Status status = stub->CloseAccount(&context, request, &response);
      expect(status.ok() && response.closed() &&
                 response.closed_at().seconds() == first_closed_at,
             "gRPC CloseAccount replays the recorded closed_at for a same-payload replay");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, writer);
      cms::v1::CloseAccountRequest request;
      request.set_principal_id(target_id);
      request.set_reason("different reason");
      request.set_idempotency_key(close_key);
      cms::v1::CloseAccountResponse response;
      const grpc::Status status = stub->CloseAccount(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::ABORTED,
             "gRPC CloseAccount rejects the same key with a different payload");
    }
    auto self_suffix = cms::auth::generate_uuid_v7();
    assert(self_suffix.has_value());
    const std::string self_email = "self-close-" + *self_suffix + "@school.ac.th";
    const std::string self_id = insert_principal(*pool, self_email, "correct-horse-battery");
    const std::string self_assertion =
        mint_assertion_with(*key, self_id, "learner", {"content:read"});
    grpc::ClientContext self_context;
    attach_metadata(self_context, self_assertion);
    cms::v1::CloseAccountRequest self_request;
    self_request.set_principal_id(self_id);
    self_request.set_reason("self erasure");
    self_request.set_idempotency_key("close-self-" + self_id);
    cms::v1::CloseAccountResponse self_response;
    const grpc::Status self_status =
        stub->CloseAccount(&self_context, self_request, &self_response);
    expect(self_status.ok() && self_response.closed(),
           "gRPC CloseAccount allows a principal to close itself without user:write");
  }
  {
    const std::string mismatch_assertion =
        mint_assertion_with(*key, principal_id, "admin", {"user:read", "content:read"});
    grpc::ClientContext revoke_context;
    attach_metadata(revoke_context, mismatch_assertion);
    cms::v1::RevokeBrowserSessionRequest revoke_request;
    revoke_request.set_session_id(session_id);
    revoke_request.set_revoke_entire_family(false);
    revoke_request.set_idempotency_key("revoke-mismatch-" + session_id);
    cms::v1::RevokeBrowserSessionResponse revoke_response;
    const grpc::Status revoke_status =
        stub->RevokeBrowserSession(&revoke_context, revoke_request, &revoke_response);
    expect(revoke_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "gRPC RevokeBrowserSession rejects a session owned by another principal");

    grpc::ClientContext stepup_context;
    attach_metadata(stepup_context, mismatch_assertion);
    cms::v1::ElevateStepUpRequest stepup_request;
    stepup_request.set_session_id(session_id);
    stepup_request.set_recovery_code("00000000-0000-0000-0000-000000000000");
    stepup_request.set_idempotency_key("stepup-mismatch-" + session_id);
    cms::v1::ElevateStepUpResponse stepup_response;
    const grpc::Status stepup_status =
        stub->ElevateStepUp(&stepup_context, stepup_request, &stepup_response);
    expect(stepup_status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               stepup_status.error_message().find("another principal") != std::string::npos,
           "gRPC ElevateStepUp rejects a session owned by another principal");
  }
  {
    const std::string owner_assertion =
        mint_assertion_with(*key, grpc_principal, "learner", {"content:read"});
    const std::string revoke_key = "revoke-ok-" + session_id;
    grpc::ClientContext context;
    attach_metadata(context, owner_assertion);
    cms::v1::RevokeBrowserSessionRequest request;
    request.set_session_id(session_id);
    request.set_revoke_entire_family(false);
    request.set_idempotency_key(revoke_key);
    cms::v1::RevokeBrowserSessionResponse response;
    const grpc::Status status = stub->RevokeBrowserSession(&context, request, &response);
    expect(status.ok() && response.revoked_count() == 1,
           "gRPC RevokeBrowserSession revokes the caller's own session");
    grpc::ClientContext replay_context;
    attach_metadata(replay_context, owner_assertion);
    cms::v1::RevokeBrowserSessionResponse replay_response;
    const grpc::Status replay_status =
        stub->RevokeBrowserSession(&replay_context, request, &replay_response);
    expect(replay_status.ok() && replay_response.revoked_count() == 1,
           "gRPC RevokeBrowserSession replays the recorded revoked count");
  }
  {
    auto rl_suffix = cms::auth::generate_uuid_v7();
    assert(rl_suffix.has_value());
    const std::string rl_email = "rl-" + *rl_suffix + "@school.ac.th";
    const std::string rl_id = insert_principal(*pool, rl_email, "correct-horse-battery");
    expect(!rl_id.empty(), "insert rate-limit test principal");
    for (int i = 0; i < 5; ++i) {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(rl_email);
      request.set_password("wrong-password-123");
      request.set_user_agent("RateUA");
      request.set_client_ip("192.0.2.101");
      request.set_idempotency_key("rl-fail-" + rl_id + "-" + std::to_string(i));
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "wrong password attempt fails with permission denied");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(rl_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("RateUA");
      request.set_client_ip("192.0.2.101");
      request.set_idempotency_key("rl-hard-" + rl_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
                 status.error_message().find("rate limited") != std::string::npos,
             "hard lockout is keyed on (account, source) so the same source stays locked");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(rl_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("RateUA");
      request.set_client_ip("192.0.2.120");
      request.set_idempotency_key("rl-other-source-" + rl_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.ok() && !response.opaque_session_token().empty(),
             "the same account from a different source is not hard-locked");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(grpc_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("RateUA");
      request.set_client_ip("192.0.2.101");
      request.set_idempotency_key("rl-other-account-" + rl_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.ok() && !response.opaque_session_token().empty(),
             "a different account signing in from the same source IP is not locked out");
    }
    auto soft_suffix = cms::auth::generate_uuid_v7();
    assert(soft_suffix.has_value());
    const std::string soft_email = "soft-" + *soft_suffix + "@school.ac.th";
    const std::string soft_id = insert_principal(*pool, soft_email, "correct-horse-battery");
    expect(!soft_id.empty(), "insert soft-throttle test principal");
    for (int i = 0; i < 20; ++i) {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(soft_email);
      request.set_password("wrong-password-123");
      request.set_user_agent("RateUA");
      request.set_client_ip("198.51.100." + std::to_string(1 + i));
      request.set_idempotency_key("soft-fail-" + soft_id + "-" + std::to_string(i));
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "distributed wrong password attempt fails with permission denied");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(soft_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("RateUA");
      request.set_client_ip("198.51.100.100");
      request.set_idempotency_key("soft-throttled-" + soft_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      bool bounded_delay = false;
      if (status.error_code() == grpc::StatusCode::PERMISSION_DENIED) {
        const std::string message = status.error_message();
        const std::string marker = "temporarily throttled; retry after ";
        const auto pos = message.find(marker);
        if (pos != std::string::npos) {
          const std::string tail = message.substr(pos + marker.size());
          const int seconds = std::atoi(tail.c_str());
          bounded_delay = seconds >= 1 && seconds <= 3;
        }
      }
      expect(bounded_delay,
             "account-global throttle bounds a victim's delay instead of hard-locking the account");
    }
  }
  {
    auto st_suffix = cms::auth::generate_uuid_v7();
    assert(st_suffix.has_value());
    const std::string st_email = "stepup-" + *st_suffix + "@school.ac.th";
    const std::string st_id = insert_principal(*pool, st_email, "correct-horse-battery");
    expect(!st_id.empty(), "insert step-up rate-limit principal");
    std::string st_session;
    {
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(st_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("StepUpUA");
      request.set_client_ip("192.0.2.125");
      request.set_idempotency_key("stepup-login-" + st_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.ok(), "create session for step-up rate-limit test");
      st_session = response.session().session_id();
    }
    const std::string st_assertion = mint_assertion_with(*key, st_id, "learner", {"content:read"});
    for (int i = 0; i < 5; ++i) {
      grpc::ClientContext context;
      attach_metadata(context, st_assertion);
      cms::v1::ElevateStepUpRequest request;
      request.set_session_id(st_session);
      request.set_recovery_code("00000000-0000-0000-0000-00000000000" + std::to_string(i));
      request.set_idempotency_key("stepup-fail-" + st_id + "-" + std::to_string(i));
      cms::v1::ElevateStepUpResponse response;
      const grpc::Status status = stub->ElevateStepUp(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "wrong step-up recovery code fails with permission denied");
    }
    grpc::ClientContext context;
    attach_metadata(context, st_assertion);
    cms::v1::ElevateStepUpRequest request;
    request.set_session_id(st_session);
    request.set_recovery_code("00000000-0000-0000-0000-000000000099");
    request.set_idempotency_key("stepup-locked-" + st_id);
    cms::v1::ElevateStepUpResponse response;
    const grpc::Status status = stub->ElevateStepUp(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               status.error_message().find("rate limited") != std::string::npos,
           "ElevateStepUp locks out after bounded failed attempts");
  }
  {
    auto pk_suffix = cms::auth::generate_uuid_v7();
    assert(pk_suffix.has_value());
    const std::string pk_email = "pk-" + *pk_suffix + "@school.ac.th";
    for (int i = 0; i < 5; ++i) {
      auto cid = cms::auth::generate_uuid_v7();
      assert(cid.has_value());
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::VerifyPasskeyAssertionRequest request;
      request.set_challenge_id(*cid);
      request.set_assertion_json("{}");
      request.set_email(pk_email);
      request.set_client_ip("192.0.2.131");
      request.set_idempotency_key("pk-fail-" + *cid);
      cms::v1::VerifyPasskeyAssertionResponse response;
      const grpc::Status status = stub->VerifyPasskeyAssertion(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "passkey assertion with an unknown challenge fails");
    }
    auto cid = cms::auth::generate_uuid_v7();
    assert(cid.has_value());
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::VerifyPasskeyAssertionRequest request;
    request.set_challenge_id(*cid);
    request.set_assertion_json("{}");
    request.set_email(pk_email);
    request.set_client_ip("192.0.2.131");
    request.set_idempotency_key("pk-locked-" + *cid);
    cms::v1::VerifyPasskeyAssertionResponse response;
    const grpc::Status status = stub->VerifyPasskeyAssertion(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               status.error_message().find("rate limited") != std::string::npos,
           "VerifyPasskeyAssertion hard lockout applies to the same account and source");
    auto other_cid = cms::auth::generate_uuid_v7();
    assert(other_cid.has_value());
    grpc::ClientContext other_context;
    attach_metadata(other_context, assertion);
    cms::v1::VerifyPasskeyAssertionRequest other_request;
    other_request.set_challenge_id(*other_cid);
    other_request.set_assertion_json("{}");
    other_request.set_email(pk_email);
    other_request.set_client_ip("192.0.2.141");
    other_request.set_idempotency_key("pk-other-source-" + *other_cid);
    cms::v1::VerifyPasskeyAssertionResponse other_response;
    const grpc::Status other_status =
        stub->VerifyPasskeyAssertion(&other_context, other_request, &other_response);
    expect(other_status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               other_status.error_message().find("rate limited") == std::string::npos &&
               other_status.error_message().find("throttled") == std::string::npos,
           "VerifyPasskeyAssertion account from another source is not hard-locked");
  }
  {
    const std::string shared_source = "192.0.2.200";
    auto source_suffix = cms::auth::generate_uuid_v7();
    assert(source_suffix.has_value());
    for (int i = 0; i < 100; ++i) {
      auto cid = cms::auth::generate_uuid_v7();
      assert(cid.has_value());
      grpc::ClientContext context;
      attach_metadata(context, assertion);
      cms::v1::VerifyPasskeyAssertionRequest request;
      request.set_challenge_id(*cid);
      request.set_assertion_json("{}");
      request.set_email("src-" + *source_suffix + "-" + std::to_string(i) + "@school.ac.th");
      request.set_client_ip(shared_source);
      request.set_idempotency_key("src-fail-" + *cid);
      cms::v1::VerifyPasskeyAssertionResponse response;
      const grpc::Status status = stub->VerifyPasskeyAssertion(&context, request, &response);
      if (!status.ok() && status.error_message().find("source rate limited") != std::string::npos) {
        break;
      }
    }
    auto final_cid = cms::auth::generate_uuid_v7();
    assert(final_cid.has_value());
    grpc::ClientContext context;
    attach_metadata(context, assertion);
    cms::v1::VerifyPasskeyAssertionRequest request;
    request.set_challenge_id(*final_cid);
    request.set_assertion_json("{}");
    request.set_email("src-final-" + *source_suffix + "@school.ac.th");
    request.set_client_ip(shared_source);
    request.set_idempotency_key("src-locked-" + *final_cid);
    cms::v1::VerifyPasskeyAssertionResponse response;
    const grpc::Status status = stub->VerifyPasskeyAssertion(&context, request, &response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED &&
               status.error_message().find("source rate limited") != std::string::npos,
           "per-source bucket rate limits a flood of attempts from one source IP");
  }
  {
    auto conc_suffix = cms::auth::generate_uuid_v7();
    assert(conc_suffix.has_value());
    const std::string conc_email = "conc-" + *conc_suffix + "@school.ac.th";
    const std::string conc_id = insert_principal(*pool, conc_email, "correct-horse-battery");
    expect(!conc_id.empty(), "insert principal for concurrent idempotency test");
    const std::string conc_key = "conc-key-" + conc_id;
    std::atomic<bool> go{false};
    grpc::Status s1;
    grpc::Status s2;
    auto worker = [&](grpc::Status& out) {
      grpc::ClientContext ctx;
      attach_metadata(ctx, assertion);
      cms::v1::CreateBrowserSessionRequest req;
      req.set_email(conc_email);
      req.set_password("correct-horse-battery");
      req.set_user_agent("ConcUA");
      req.set_client_ip("192.0.2.145");
      req.set_idempotency_key(conc_key);
      cms::v1::CreateBrowserSessionResponse resp;
      while (!go.load()) {
        std::this_thread::yield();
      }
      out = stub->CreateBrowserSession(&ctx, req, &resp);
    };
    std::thread t1(worker, std::ref(s1));
    std::thread t2(worker, std::ref(s2));
    go.store(true);
    t1.join();
    t2.join();
    const int ok_count = (s1.ok() ? 1 : 0) + (s2.ok() ? 1 : 0);
    const int conflict_count = (s1.error_code() == grpc::StatusCode::ABORTED ? 1 : 0) +
                               (s2.error_code() == grpc::StatusCode::ABORTED ? 1 : 0);
    expect(ok_count == 1 && conflict_count == 1,
           "concurrent same-key CreateBrowserSession yields one session and one conflict");
    auto count_conn = pool->acquire();
    assert(count_conn.has_value());
    auto count_res = count_conn->exec_params(
        "SELECT count(*)::text FROM browser_sessions WHERE principal_id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(conc_id)});
    expect(count_res.has_value() && count_res->row_count() == 1 &&
               count_res->text(0, 0) == "1",
           "concurrent same-key CreateBrowserSession leaves no orphan session");
    grpc::ClientContext diff_context;
    attach_metadata(diff_context, assertion);
    cms::v1::CreateBrowserSessionRequest diff_request;
    diff_request.set_email(conc_email);
    diff_request.set_password("different-password-123");
    diff_request.set_user_agent("ConcUA");
    diff_request.set_client_ip("192.0.2.145");
    diff_request.set_idempotency_key(conc_key);
    cms::v1::CreateBrowserSessionResponse diff_response;
    const grpc::Status diff_status =
        stub->CreateBrowserSession(&diff_context, diff_request, &diff_response);
    expect(diff_status.error_code() == grpc::StatusCode::ABORTED &&
               diff_status.error_message().find("different request") != std::string::npos,
           "reusing an idempotency key with a different payload conflicts");
    auto count_after_conn = pool->acquire();
    assert(count_after_conn.has_value());
    auto count_after_res = count_after_conn->exec_params(
        "SELECT count(*)::text FROM browser_sessions WHERE principal_id = $1::uuid",
        std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(conc_id)});
    expect(count_after_res.has_value() && count_after_res->text(0, 0) == "1",
           "a conflicting idempotency key creates no additional session row");
  }
  {
    auto teacher_suffix = cms::auth::generate_uuid_v7();
    assert(teacher_suffix.has_value());
    const std::string teacher_email = "tgrpc-" + *teacher_suffix + "@school.ac.th";
    const std::vector<std::string> teacher_caps{"content:read", "classroom:read"};
    const std::string teacher_id = insert_principal_kind(*pool, teacher_email,
                                                         "correct-horse-battery", "service",
                                                         "Teacher Grpc", teacher_caps);
    expect(!teacher_id.empty(), "insert teacher principal for gRPC teacher test");
    const std::string teacher_assertion =
        mint_assertion_with(*key, teacher_id, "teacher", {"content:read", "classroom:read"});
    grpc::ClientContext login_context;
    attach_metadata(login_context, teacher_assertion);
    cms::v1::CreateBrowserSessionRequest login_request;
    login_request.set_email(teacher_email);
    login_request.set_password("correct-horse-battery");
    login_request.set_user_agent("TeacherUA");
    login_request.set_client_ip("192.0.2.150");
    login_request.set_idempotency_key("teacher-login-" + teacher_id);
    cms::v1::CreateBrowserSessionResponse login_response;
    const grpc::Status login_status =
        stub->CreateBrowserSession(&login_context, login_request, &login_response);
    expect(login_status.ok() &&
               login_response.session().actor().kind() == cms::v1::ACTOR_KIND_TEACHER,
           "gRPC CreateBrowserSession emits ACTOR_KIND_TEACHER for a teacher principal");
    grpc::ClientContext resolve_context;
    attach_metadata(resolve_context, teacher_assertion);
    cms::v1::ResolvePrincipalRequest resolve_request;
    resolve_request.set_principal_id(teacher_id);
    cms::v1::ResolvePrincipalResponse resolve_response;
    const grpc::Status resolve_status =
        stub->ResolvePrincipal(&resolve_context, resolve_request, &resolve_response);
    expect(resolve_status.ok() &&
               resolve_response.actor().kind() == cms::v1::ACTOR_KIND_TEACHER,
           "gRPC ResolvePrincipal emits ACTOR_KIND_TEACHER for a teacher principal");
    grpc::ClientContext mint_context;
    attach_metadata(mint_context, assertion);
    cms::v1::MintServiceAssertionRequest mint_request;
    mint_request.set_target_service("classroom");
    mint_request.set_ttl_seconds(60);
    mint_request.mutable_subject()->set_kind(cms::v1::ACTOR_KIND_TEACHER);
    mint_request.mutable_subject()->set_id(teacher_id);
    mint_request.mutable_subject()->add_capabilities(cms::v1::CAPABILITY_CLASSROOM_READ);
    mint_request.set_session_id(login_response.session().session_id());
    cms::v1::MintServiceAssertionResponse mint_response;
    const grpc::Status mint_status =
        stub->MintServiceAssertion(&mint_context, mint_request, &mint_response);
    expect(mint_status.ok(), "gRPC MintServiceAssertion accepts a teacher subject from gateway");
    if (mint_status.ok()) {
      cms::crypto::VerifyAssertionOptions options{"classroom", "cms-gateway", "cms-auth", 0, 5, 300,
                                                  ""};
      options.now_epoch_seconds = mint_response.expires_at().seconds() - 30;
      auto verified = cms::crypto::verify_assertion(key->keypair.public_key(),
                                                    mint_response.paseto_assertion(), options);
      expect(verified.has_value() && verified->actor_kind == "teacher" &&
                 verified->sub == teacher_id,
             "gRPC teacher assertion carries actor_kind teacher");
    }
  }
  {
    auto totp_suffix = cms::auth::generate_uuid_v7();
    assert(totp_suffix.has_value());
    const std::string totp_email = "totp-" + *totp_suffix + "@school.ac.th";
    const std::string totp_id = insert_principal(*pool, totp_email, "correct-horse-battery");
    expect(!totp_id.empty(), "insert TOTP test principal");
    auto secret = cms::auth::generate_totp_secret();
    assert(secret.has_value());
    {
      auto tconn = pool->acquire();
      assert(tconn.has_value());
      auto ttx = cms::db::PgTransaction::begin(*tconn);
      assert(ttx.has_value());
      auto enrolled = cms::auth::enroll_totp_factor(*ttx, config.sealer, totp_id, *secret, 1);
      assert(enrolled.has_value());
      auto tnow = cms::auth::db_now_epoch(*ttx);
      assert(tnow.has_value());
      auto code = cms::auth::compute_totp_code(*secret, *tnow);
      assert(code.has_value());
      auto confirmed =
          cms::auth::confirm_totp_enrollment(*ttx, config.sealer, totp_id, *code, *tnow);
      assert(confirmed.has_value());
      assert(ttx->commit().has_value());
    }
    const std::string totp_assertion = mint_assertion_with(*key, totp_id, "learner", {"content:read"});
    std::string totp_challenge;
    {
      grpc::ClientContext context;
      attach_metadata(context, totp_assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(totp_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("TotpUA");
      request.set_client_ip("192.0.2.160");
      request.set_idempotency_key("totp-login-" + totp_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.ok() && response.requires_totp() && !response.challenge_id().empty(),
             "gRPC CreateBrowserSession returns a TOTP challenge");
      totp_challenge = response.challenge_id();
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, totp_assertion);
      cms::v1::VerifyTotpOrRecoveryRequest request;
      request.set_challenge_id(totp_challenge);
      request.set_code("000000");
      request.set_is_recovery_code(false);
      request.set_idempotency_key("totp-bad-" + totp_id);
      cms::v1::VerifyTotpOrRecoveryResponse response;
      const grpc::Status status = stub->VerifyTotpOrRecovery(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "wrong TOTP code fails with permission denied");
    }
    {
      auto cconn = pool->acquire();
      assert(cconn.has_value());
      auto consumed = cconn->exec_params(
          "SELECT (consumed_at IS NOT NULL)::text FROM auth_challenges WHERE id = $1::uuid",
          std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(totp_challenge)});
      expect(consumed.has_value() && consumed->row_count() == 1 && consumed->text(0, 0) == "true",
             "failed TOTP verification leaves the challenge burned in its own committed tx");
      auto sessions = cconn->exec_params(
          "SELECT count(*)::text FROM browser_sessions WHERE principal_id = $1::uuid",
          std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(totp_id)});
      expect(sessions.has_value() && sessions->text(0, 0) == "0",
             "failed TOTP verification leaves no orphan browser session");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, totp_assertion);
      cms::v1::VerifyTotpOrRecoveryRequest request;
      request.set_challenge_id(totp_challenge);
      auto now_epoch = static_cast<std::int64_t>(std::time(nullptr));
      auto code = cms::auth::compute_totp_code(*secret, now_epoch);
      assert(code.has_value());
      request.set_code(*code);
      request.set_idempotency_key("totp-burned-" + totp_id);
      cms::v1::VerifyTotpOrRecoveryResponse response;
      const grpc::Status status = stub->VerifyTotpOrRecovery(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
             "retrying a burned TOTP challenge with the right code is rejected");
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, totp_assertion);
      cms::v1::CreateBrowserSessionRequest request;
      request.set_email(totp_email);
      request.set_password("correct-horse-battery");
      request.set_user_agent("TotpUA");
      request.set_client_ip("192.0.2.160");
      request.set_idempotency_key("totp-login-2-" + totp_id);
      cms::v1::CreateBrowserSessionResponse response;
      const grpc::Status status = stub->CreateBrowserSession(&context, request, &response);
      expect(status.ok() && response.requires_totp(), "second TOTP login starts a fresh challenge");
      grpc::ClientContext verify_context;
      attach_metadata(verify_context, totp_assertion);
      cms::v1::VerifyTotpOrRecoveryRequest verify_request;
      verify_request.set_challenge_id(response.challenge_id());
      auto now_epoch = static_cast<std::int64_t>(std::time(nullptr));
      auto code = cms::auth::compute_totp_code(*secret, now_epoch);
      assert(code.has_value());
      verify_request.set_code(*code);
      verify_request.set_idempotency_key("totp-ok-" + totp_id);
      cms::v1::VerifyTotpOrRecoveryResponse verify_response;
      const grpc::Status verify_status =
          stub->VerifyTotpOrRecovery(&verify_context, verify_request, &verify_response);
      expect(verify_status.ok() && !verify_response.opaque_session_token().empty(),
             "fresh TOTP challenge with the right code issues a session");
    }
  }
  {
    auto rp_suffix = cms::auth::generate_uuid_v7();
    assert(rp_suffix.has_value());
    const std::string rp_email = "rp-" + *rp_suffix + "@school.ac.th";
    const std::string rp_id = insert_principal(*pool, rp_email, "correct-horse-battery");
    expect(!rp_id.empty(), "insert RegisterPasskey test principal");
    const std::string rp_assertion = mint_assertion_with(*key, rp_id, "learner", {"content:read"});
    std::string challenge1;
    std::string challenge2;
    std::string options2;
    {
      grpc::ClientContext context;
      attach_metadata(context, rp_assertion);
      cms::v1::BeginPasskeyRegistrationRequest request;
      request.set_principal_id(rp_id);
      cms::v1::BeginPasskeyRegistrationResponse response;
      const grpc::Status status = stub->BeginPasskeyRegistration(&context, request, &response);
      expect(status.ok() && !response.challenge_id().empty(),
             "gRPC BeginPasskeyRegistration starts a challenge");
      challenge1 = response.challenge_id();
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, rp_assertion);
      cms::v1::BeginPasskeyRegistrationRequest request;
      request.set_principal_id(rp_id);
      cms::v1::BeginPasskeyRegistrationResponse response;
      const grpc::Status status = stub->BeginPasskeyRegistration(&context, request, &response);
      expect(status.ok() && !response.challenge_id().empty(),
             "gRPC BeginPasskeyRegistration starts a second challenge");
      challenge2 = response.challenge_id();
      options2 = response.public_key_options_json();
    }
    {
      grpc::ClientContext context;
      attach_metadata(context, rp_assertion);
      cms::v1::RegisterPasskeyRequest request;
      request.set_principal_id(rp_id);
      request.set_challenge_id(challenge1);
      request.set_attestation_json("{}");
      request.set_friendly_name("Broken");
      request.set_idempotency_key("rp-bad-" + rp_id);
      cms::v1::RegisterPasskeyResponse response;
      const grpc::Status status = stub->RegisterPasskey(&context, request, &response);
      expect(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
             "malformed attestation fails with invalid argument");
    }
    {
      auto cconn = pool->acquire();
      assert(cconn.has_value());
      auto state = cconn->exec_params(
          "SELECT (SELECT (consumed_at IS NOT NULL)::text FROM auth_challenges WHERE id = $1::uuid),"
          "       (SELECT (consumed_at IS NOT NULL)::text FROM auth_challenges WHERE id = $2::uuid),"
          "       (SELECT count(*)::text FROM webauthn_credentials WHERE principal_id = $3::uuid)",
          std::array<cms::db::PgParam, 3>{cms::db::PgParam::text(challenge1),
                                          cms::db::PgParam::text(challenge2),
                                          cms::db::PgParam::text(rp_id)});
      expect(state.has_value() && state->row_count() == 1 && state->text(0, 0) == "true" &&
                 state->text(0, 1) == "false" && state->text(0, 2) == "0",
             "failed RegisterPasskey burns exactly its own challenge and stores no credential");
    }
    {
      auto options = cms::auth::parse_json(options2);
      assert(options.has_value());
      auto challenge_b64 = options->string_at("challenge");
      assert(challenge_b64.has_value());
      auto passkey_key = cms::crypto::Ed25519Keypair::generate();
      assert(passkey_key.has_value());
      auto cose = cms::auth::encode_cose_ed25519_public_key(passkey_key->public_key());
      assert(cose.has_value());
      const std::vector<std::uint8_t> cred_id{2, 4, 6, 8, 10, 12};
      const auto auth_data =
          make_registration_auth_data(config.flow.webauthn_rp_id, cred_id, *cose);
      const auto att_obj = make_attestation_object(auth_data);
      const std::string client_data = "{\"type\":\"webauthn.create\",\"challenge\":\"" +
                                      *challenge_b64 + "\",\"origin\":\"" +
                                      config.flow.webauthn_origin + "\"}";
      const std::string att_json =
          "{\"id\":\"" + cms::auth::encode_b64url(cred_id) + "\",\"response\":{\"clientDataJSON\":\"" +
          cms::auth::encode_b64url(std::span<const std::uint8_t>(
              reinterpret_cast<const std::uint8_t*>(client_data.data()), client_data.size())) +
          "\",\"attestationObject\":\"" + cms::auth::encode_b64url(att_obj) + "\"}}";
      grpc::ClientContext context;
      attach_metadata(context, rp_assertion);
      cms::v1::RegisterPasskeyRequest request;
      request.set_principal_id(rp_id);
      request.set_challenge_id(challenge2);
      request.set_attestation_json(att_json);
      request.set_friendly_name("Grpc Key");
      request.set_idempotency_key("rp-ok-" + rp_id);
      cms::v1::RegisterPasskeyResponse response;
      const grpc::Status status = stub->RegisterPasskey(&context, request, &response);
      expect(status.ok() && response.credential_id() == cms::auth::encode_b64url(cred_id),
             "valid attestation registers the passkey on the second challenge");
      auto cconn = pool->acquire();
      assert(cconn.has_value());
      auto count = cconn->exec_params(
          "SELECT count(*)::text FROM webauthn_credentials WHERE principal_id = $1::uuid",
          std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(rp_id)});
      expect(count.has_value() && count->text(0, 0) == "1",
             "successful RegisterPasskey stores exactly one credential");
    }
  }
  {
    auto src_suffix = cms::auth::generate_uuid_v7();
    assert(src_suffix.has_value());
    const std::string src_email = "totpsrc-" + *src_suffix + "@school.ac.th";
    const std::string src_id = insert_principal(*pool, src_email, "correct-horse-battery");
    expect(!src_id.empty(), "insert TOTP source-bucket principal");
    auto secret = cms::auth::generate_totp_secret();
    assert(secret.has_value());
    {
      auto tconn = pool->acquire();
      assert(tconn.has_value());
      auto ttx = cms::db::PgTransaction::begin(*tconn);
      assert(ttx.has_value());
      assert(cms::auth::enroll_totp_factor(*ttx, config.sealer, src_id, *secret, 1).has_value());
      auto tnow = cms::auth::db_now_epoch(*ttx);
      assert(tnow.has_value());
      auto code = cms::auth::compute_totp_code(*secret, *tnow);
      assert(code.has_value());
      assert(cms::auth::confirm_totp_enrollment(*ttx, config.sealer, src_id, *code, *tnow)
                 .has_value());
      assert(ttx->commit().has_value());
    }
    std::vector<std::string> challenge_ids;
    {
      auto tconn = pool->acquire();
      assert(tconn.has_value());
      auto ttx = cms::db::PgTransaction::begin(*tconn);
      assert(ttx.has_value());
      std::array<std::uint8_t, 32> challenge_bytes{};
      for (int i = 0; i < 101; ++i) {
        auto cid = cms::auth::generate_uuid_v7();
        assert(cid.has_value());
        challenge_ids.push_back(*cid);
        auto inserted = ttx->exec_params(
            "INSERT INTO auth_challenges (id, kind, principal_id, challenge, client_ip, expires_at)"
            " VALUES ($1::uuid, 'totp_login', $2::uuid, $3::bytea, '192.0.2.250',"
            "         now() + interval '5 minutes')",
            std::array<cms::db::PgParam, 3>{
                cms::db::PgParam::text(*cid), cms::db::PgParam::text(src_id),
                cms::db::PgParam::binary(
                    std::as_bytes(std::span<const std::uint8_t>(challenge_bytes)))});
        assert(inserted.has_value());
      }
      assert(ttx->commit().has_value());
    }
    const std::string src_assertion = mint_assertion_with(*key, src_id, "learner", {"content:read"});
    bool source_locked = false;
    for (const auto& cid : challenge_ids) {
      grpc::ClientContext context;
      attach_metadata(context, src_assertion);
      cms::v1::VerifyTotpOrRecoveryRequest request;
      request.set_challenge_id(cid);
      request.set_code("000000");
      request.set_idempotency_key("totpsrc-" + cid);
      cms::v1::VerifyTotpOrRecoveryResponse response;
      const grpc::Status status = stub->VerifyTotpOrRecovery(&context, request, &response);
      if (status.error_message().find("source rate limited") != std::string::npos) {
        source_locked = true;
        break;
      }
    }
    expect(source_locked, "VerifyTotpOrRecovery locks the per-source bucket on a flood");
  }
  (*running)->Shutdown();
}
