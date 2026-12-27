#include "../src/classroom_service.hpp"
#include "../src/submission_gateway.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <sodium.h>

#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/server.hpp>
#include <cms/v1/classroom.grpc.pb.h>
#include <cms/v1/submission.grpc.pb.h>

namespace {

int g_failures = 0;

void expect(bool condition, const char* label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

auto run(const std::string& command) -> bool { return std::system(command.c_str()) == 0; }

std::string g_cert_dir;

auto issue(const std::string& name, const std::string& san) -> bool {
  const std::string prefix = g_cert_dir + "/" + name;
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
  return run("openssl x509 -req -in " + prefix + ".csr -CA " + g_cert_dir +
             "/ca.crt -CAkey " + g_cert_dir + "/ca.key -CAcreateserial -out " + prefix +
             ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
}

auto mint(const cms::crypto::Ed25519Keypair& keypair, std::int64_t now,
          std::string actor_kind, std::string subject, std::vector<std::string> caps)
    -> std::string {
  cms::crypto::AssertionClaims claims;
  claims.iss = "cms-auth";
  claims.aud = "classroom";
  claims.sub = std::move(subject);
  claims.actor_kind = std::move(actor_kind);
  claims.caps = std::move(caps);
  claims.iat = now;
  claims.exp = now + 60;
  claims.jti = "rpc-test-cls-1";
  claims.peer_san = "cms-gateway";
  claims.kid = "k1";
  return cms::crypto::mint_assertion(keypair, claims).value_or(std::string{});
}

class FakeSubmissionService final : public cms::v1::SubmissionService::Service {
 public:
  std::size_t detail_count{0};
  std::size_t source_bytes{0};
  std::chrono::milliseconds delay{0};
  std::chrono::milliseconds source_delay{0};
  int list_calls{0};
  int get_calls{0};

  grpc::Status ListSubmissions(grpc::ServerContext* /*context*/,
                               const cms::v1::ListSubmissionsRequest* request,
                               cms::v1::ListSubmissionsResponse* response) override {
    ++list_calls;
    if (delay.count() > 0) {
      std::this_thread::sleep_for(delay);
    }
    for (std::size_t i = 0; i < detail_count; ++i) {
      auto* detail = response->add_submissions();
      detail->set_submission_id("sub-" + std::to_string(i));
      detail->set_principal_id("pri-" + std::to_string(i));
      detail->set_language(cms::v1::LANGUAGE_ID_CPP17);
      detail->set_classroom_id(request->classroom_id());
      detail->set_assignment_id(request->assignment_id());
    }
    response->mutable_page_info()->set_has_more(false);
    return grpc::Status::OK;
  }

  grpc::Status GetSubmission(grpc::ServerContext* /*context*/,
                             const cms::v1::GetSubmissionRequest* request,
                             cms::v1::GetSubmissionResponse* response) override {
    ++get_calls;
    if (source_delay.count() > 0) {
      std::this_thread::sleep_for(source_delay);
    }
    response->mutable_submission()->set_submission_id(request->submission_id());
    response->set_source_bytes(std::string(source_bytes, 'x'));
    return grpc::Status::OK;
  }
};

auto make_gateway(const std::shared_ptr<grpc::Channel>& channel,
                  cms::classroom::SubmissionFetchLimits limits =
                      cms::classroom::SubmissionFetchLimits{},
                  std::chrono::milliseconds rpc_deadline = std::chrono::milliseconds{50}) {
  auto provider = std::make_shared<cms::rpc::StaticAssertionProvider>(
      "test-assertion", static_cast<std::int64_t>(std::time(nullptr)) + 3600);
  cms::rpc::OutgoingCallOptions options;
  options.target_service = "submission";
  options.subject.sub = "classroom";
  options.subject.actor_kind = "service";
  options.subject.caps = {"submission:read"};
  return std::make_shared<cms::classroom::GrpcSubmissionGateway>(
      channel, provider, options, rpc_deadline, limits);
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    return 1;
  }
  const char* dsn = std::getenv("CMS_WAVE3_CLASSROOM_DSN");
  if (dsn == nullptr || dsn[0] == '\0') {
    std::cout << "classroom_rpc_test: skipped (CMS_WAVE3_CLASSROOM_DSN not set)\n";
    return 0;
  }
  g_cert_dir =
      (std::filesystem::temp_directory_path() /
       ("cms_classroom_rpc_" + std::to_string(static_cast<long long>(::getpid()))))
          .string();
  std::filesystem::create_directories(g_cert_dir);
  expect(run("openssl genrsa -out " + g_cert_dir + "/ca.key 2048 >/dev/null 2>&1"),
         "ca key generated");
  expect(run("openssl req -x509 -new -key " + g_cert_dir + "/ca.key -out " + g_cert_dir +
                 "/ca.crt -days 2 -subj \"/CN=cms-test-ca\" >/dev/null 2>&1"),
         "ca cert generated");
  expect(issue("srv", "cms-classroom"), "server cert issued");
  expect(issue("gw", "cms-gateway"), "gateway cert issued");

  auto keypair = cms::crypto::Ed25519Keypair::generate();
  expect(keypair.has_value(), "assertion key generated");
  if (!keypair.has_value()) {
    return 1;
  }
  auto keys = std::make_shared<cms::rpc::StaticKeySource>();
  keys->add_keypair("k1", *keypair);

  auto pool_cfg = cms::rpc::make_pg_pool_config(dsn, 4, "cms-classroom-rpc-test");
  expect(pool_cfg.has_value(), "pool config");
  if (!pool_cfg.has_value()) {
    return 1;
  }
  auto pool = cms::db::PgPool::create(*pool_cfg);
  expect(pool.has_value(), "pool created");
  if (!pool.has_value()) {
    return 1;
  }
  cms::classroom::ClassroomGrpcService service{*pool, nullptr};

  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = "classroom";
  config.mtls = cms::rpc::MtlsConfig{
      .cert_path = g_cert_dir + "/srv.crt",
      .key_path = g_cert_dir + "/srv.key",
      .ca_bundle_path = g_cert_dir + "/ca.crt",
      .refresh_interval_seconds = 30,
      .allowed_peer_sans = {},
      .identity = "cms-classroom",
  };
  config.key_source = keys;
  config.allowed_peer_sans = {"cms-gateway"};
  cms::rpc::RpcServer server{config};
  server.register_service(&service);
  auto started = server.start();
  expect(started.has_value(), "classroom gRPC server started");
  if (!started.has_value()) {
    std::cerr << started.error().message << '\n';
    return 1;
  }
  const std::string target = "127.0.0.1:" + std::to_string(server.bound_port());
  auto channel = cms::rpc::make_channel(cms::rpc::ChannelConfig{
      .target = target,
      .mtls = cms::rpc::MtlsConfig{
          .cert_path = g_cert_dir + "/gw.crt",
          .key_path = g_cert_dir + "/gw.key",
          .ca_bundle_path = g_cert_dir + "/ca.crt",
          .refresh_interval_seconds = 30,
          .allowed_peer_sans = {},
          .identity = "cms-gateway",
      },
      .expected_peer_san = "cms-classroom",
      .target_service = "classroom",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  expect(channel.has_value(), "classroom channel created");
  if (!channel.has_value()) {
    return 1;
  }
  auto stub = cms::v1::ClassroomService::NewStub(*channel);
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  const std::string service_subject = "01950000-0000-7000-8000-000000000001";
  const std::string token =
      mint(*keypair, now, "service", service_subject, {"classroom:read"});

  cms::v1::ListClassroomsRequest list_request;
  cms::v1::ListClassroomsResponse list_response;
  grpc::ClientContext list_context;
  list_context.AddMetadata("x-cms-assertion", token);
  list_context.AddMetadata("x-request-id", "req-classroom-1");
  list_context.AddMetadata("traceparent",
                           "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  list_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto list_status = stub->ListClassrooms(&list_context, list_request, &list_response);
  expect(list_status.ok(), "authenticated ListClassrooms succeeds over mTLS");

  cms::v1::GetSubmissionEligibilityRequest eligibility_request;
  eligibility_request.set_classroom_id("not-a-uuid");
  eligibility_request.set_assignment_id("01950000-0000-7000-8000-000000000010");
  eligibility_request.set_principal_id("01950000-0000-7000-8000-000000000001");
  cms::v1::GetSubmissionEligibilityResponse eligibility_response;
  grpc::ClientContext eligibility_context;
  eligibility_context.AddMetadata(
      "x-cms-assertion",
      mint(*keypair, now, "service", service_subject, {"classroom:read", "submission:read"}));
  eligibility_context.AddMetadata("x-request-id", "req-classroom-2");
  eligibility_context.AddMetadata("traceparent",
                                  "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  eligibility_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto eligibility_status = stub->GetSubmissionEligibility(
      &eligibility_context, eligibility_request, &eligibility_response);
  expect(eligibility_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "GetSubmissionEligibility maps invalid_argument over gRPC");

  cms::v1::ListClassroomsRequest unauth_request;
  cms::v1::ListClassroomsResponse unauth_response;
  grpc::ClientContext unauth_context;
  unauth_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto unauth_status =
      stub->ListClassrooms(&unauth_context, unauth_request, &unauth_response);
  expect(unauth_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
         "missing assertion rejected by interceptor");

  {
    const std::string admin_subject = "01950000-0000-7000-8000-000000000071";
    const std::string outsider_subject = "01950000-0000-7000-8000-000000000072";
    const std::string admin_token =
        mint(*keypair, now, "admin", admin_subject, {"classroom:read", "classroom:manage"});
    const std::string outsider_token =
        mint(*keypair, now, "admin", outsider_subject, {"classroom:read", "classroom:manage"});
    cms::v1::CreateOrganizationRequest org_request;
    org_request.set_idempotency_key("rpc-org-1");
    org_request.set_slug("rpc-school");
    org_request.set_name("RPC School");
    cms::v1::CreateOrganizationResponse org_response;
    grpc::ClientContext org_context;
    org_context.AddMetadata("x-cms-assertion", admin_token);
    org_context.AddMetadata("x-request-id", "req-classroom-3");
    org_context.AddMetadata("traceparent",
                            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    org_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto org_status =
        stub->CreateOrganization(&org_context, org_request, &org_response);
    expect(org_status.ok() && !org_response.organization_id().empty(),
           "admin creates an organization and becomes its organization member");

    cms::v1::CreateClassroomRequest classroom_request;
    classroom_request.set_idempotency_key("rpc-class-1");
    classroom_request.set_organization_id(org_response.organization_id());
    classroom_request.set_slug("rpc-algorithms");
    classroom_request.set_title("RPC Algorithms");
    classroom_request.set_term_label("2026");
    classroom_request.set_description("Live classroom");
    classroom_request.set_content_locale("en");
    cms::v1::CreateClassroomResponse classroom_response;
    grpc::ClientContext classroom_context;
    classroom_context.AddMetadata("x-cms-assertion", admin_token);
    classroom_context.AddMetadata("x-request-id", "req-classroom-4");
    classroom_context.AddMetadata("traceparent",
                                  "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    classroom_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto classroom_status = stub->CreateClassroom(
        &classroom_context, classroom_request, &classroom_response);
    expect(classroom_status.ok() && !classroom_response.classroom_id().empty(),
           "org member admin creates a classroom over gRPC");

    cms::v1::ListClassroomsRequest org_list_request;
    org_list_request.set_organization_id(org_response.organization_id());
    cms::v1::ListClassroomsResponse org_list_response;
    grpc::ClientContext org_list_context;
    org_list_context.AddMetadata("x-cms-assertion", admin_token);
    org_list_context.AddMetadata("x-request-id", "req-classroom-5");
    org_list_context.AddMetadata("traceparent",
                                 "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    org_list_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto org_list_status =
        stub->ListClassrooms(&org_list_context, org_list_request, &org_list_response);
    bool saw_owner_classroom = false;
    for (const auto& row : org_list_response.classrooms()) {
      if (row.classroom_id() == classroom_response.classroom_id() &&
          row.role() == cms::v1::CLASSROOM_ROLE_OWNER) {
        saw_owner_classroom = true;
      }
    }
    expect(org_list_status.ok() && org_list_response.classrooms_size() == 1 &&
               saw_owner_classroom,
           "org owner lists the classroom created over gRPC with owner role");

    cms::v1::CreateClassroomRequest denied_request = classroom_request;
    denied_request.set_idempotency_key("rpc-class-denied");
    denied_request.set_slug("rpc-denied");
    cms::v1::CreateClassroomResponse denied_response;
    grpc::ClientContext denied_context;
    denied_context.AddMetadata("x-cms-assertion", outsider_token);
    denied_context.AddMetadata("x-request-id", "req-classroom-6");
    denied_context.AddMetadata("traceparent",
                               "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    denied_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto denied_status =
        stub->CreateClassroom(&denied_context, denied_request, &denied_response);
    expect(denied_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "non-member admin is denied CreateClassroom over gRPC");
  }

  {
    FakeSubmissionService fake;
    int fake_port = 0;
    grpc::ServerBuilder builder;
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &fake_port);
    builder.RegisterService(&fake);
    auto fake_server = builder.BuildAndStart();
    expect(fake_server != nullptr && fake_port > 0, "fake submission server started");
    if (fake_server != nullptr) {
      auto fake_channel = grpc::CreateChannel("127.0.0.1:" + std::to_string(fake_port),
                                              grpc::InsecureChannelCredentials());
      const std::vector<cms::classroom::SourceLanguage> cpp_family{
          cms::classroom::SourceLanguage::cpp};

      fake.detail_count = 2;
      fake.source_bytes = 5;
      auto gateway = make_gateway(fake_channel);
      auto small = gateway->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family);
      expect(small.has_value() && !small->limit_exceeded && small->sources.size() == 2 &&
                 small->total_bytes == 10,
             "gateway fetches sources within the hard caps");

      cms::classroom::SubmissionFetchLimits source_cap;
      source_cap.max_sources = 2;
      auto capped_sources = make_gateway(fake_channel, source_cap);
      fake.detail_count = 3;
      fake.source_bytes = 1;
      auto over_sources = capped_sources->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family);
      expect(over_sources.has_value() && over_sources->limit_exceeded &&
                 over_sources->sources.empty() &&
                 over_sources->limit_message.find("2-source") != std::string::npos,
             "gateway caps sources and names the source limit");

      cms::classroom::SubmissionFetchLimits byte_cap;
      byte_cap.max_total_bytes = 8;
      auto capped_bytes = make_gateway(fake_channel, byte_cap);
      fake.detail_count = 2;
      fake.source_bytes = 5;
      auto over_bytes = capped_bytes->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family);
      expect(over_bytes.has_value() && over_bytes->limit_exceeded &&
                 over_bytes->sources.empty() &&
                 over_bytes->limit_message.find("8-byte") != std::string::npos,
             "gateway caps total source bytes and names the byte limit");

      cms::classroom::SubmissionFetchLimits per_source_cap;
      per_source_cap.max_source_bytes = 4;
      auto capped_source = make_gateway(fake_channel, per_source_cap);
      fake.detail_count = 1;
      fake.source_bytes = 5;
      auto over_source = capped_source->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family);
      expect(over_source.has_value() && over_source->limit_exceeded &&
                 over_source->sources.empty() &&
                 over_source->limit_message.find("4-byte per-source limit") != std::string::npos,
             "gateway caps per-source bytes and names the per-source limit");

      auto deferred = make_gateway(fake_channel);
      fake.detail_count = 1;
      fake.source_bytes = 1;
      fake.delay = std::chrono::milliseconds{300};
      const auto far_run_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
      auto timed_out = deferred->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family, far_run_deadline);
      expect(!timed_out.has_value() &&
                 timed_out.error().code == cms::ErrorCode::unavailable &&
                 timed_out.error().message.find("deadline exceeded") != std::string::npos &&
                 timed_out.error().message.find("50ms") != std::string::npos,
             "gateway reports unavailable when a per-RPC deadline expires while the run deadline "
             "is far away");
      fake.delay = std::chrono::milliseconds{0};

      const int list_calls_before_exhausted = fake.list_calls;
      const int get_calls_before_exhausted = fake.get_calls;
      auto exhausted = make_gateway(fake_channel);
      fake.source_delay = std::chrono::milliseconds{2000};
      auto over_budget = exhausted->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family, std::chrono::steady_clock::now() - std::chrono::milliseconds{1});
      expect(over_budget.has_value() && over_budget->deadline_exceeded &&
                 over_budget->sources.empty() &&
                 over_budget->deadline_message.find("deadline exceeded") != std::string::npos &&
                 fake.list_calls == list_calls_before_exhausted &&
                 fake.get_calls == get_calls_before_exhausted,
             "gateway returns the deadline outcome without calling when the run budget is spent");
      fake.source_delay = std::chrono::milliseconds{0};

      auto overall = make_gateway(fake_channel, cms::classroom::SubmissionFetchLimits{},
                                  std::chrono::milliseconds{5000});
      fake.detail_count = 3;
      fake.source_bytes = 1;
      fake.source_delay = std::chrono::milliseconds{2000};
      const auto started_at = std::chrono::steady_clock::now();
      auto over_deadline = overall->fetch_assignment_sources(
          "01950000-0000-7000-8000-000000000010", "01950000-0000-7000-8000-000000000020",
          cpp_family, started_at + std::chrono::milliseconds{100});
      const auto elapsed = std::chrono::steady_clock::now() - started_at;
      expect(over_deadline.has_value() && over_deadline->deadline_exceeded &&
                 over_deadline->sources.empty() &&
                 over_deadline->deadline_message.find("deadline exceeded") != std::string::npos &&
                 elapsed < std::chrono::milliseconds{1000},
             "gateway aborts promptly when the overall similarity deadline elapses");
      fake.source_delay = std::chrono::milliseconds{0};
      fake_server->Shutdown();
    }
  }

  (*started)->Shutdown();
  std::filesystem::remove_all(g_cert_dir);
  if (g_failures > 0) {
    std::cerr << "classroom_rpc_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "classroom_rpc_test: PASS\n";
  return 0;
}
