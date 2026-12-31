#include "../src/bank_service.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/bank/task_bank.hpp>
#include <cms/crypto/paseto.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/server.hpp>
#include <cms/v1/bank.grpc.pb.h>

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
  claims.aud = "bank";
  claims.sub = std::move(subject);
  claims.actor_kind = std::move(actor_kind);
  claims.caps = std::move(caps);
  claims.iat = now;
  claims.exp = now + 60;
  claims.jti = "rpc-test-1";
  claims.peer_san = "cms-gateway";
  claims.kid = "k1";
  return cms::crypto::mint_assertion(keypair, claims).value_or(std::string{});
}

auto call_get_task(cms::v1::BankService::Stub& stub, const std::string& token,
                   const cms::v1::GetTaskRequest& request)
    -> std::pair<grpc::Status, cms::v1::GetTaskResponse> {
  cms::v1::GetTaskResponse response;
  grpc::ClientContext context;
  context.AddMetadata("x-cms-assertion", token);
  context.AddMetadata("x-request-id", "req-bank-get");
  context.AddMetadata("traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto status = stub.GetTask(&context, request, &response);
  return {status, response};
}

auto call_list_tasks(cms::v1::BankService::Stub& stub, const std::string& token,
                     const cms::v1::ListTasksRequest& request)
    -> std::pair<grpc::Status, cms::v1::ListTasksResponse> {
  cms::v1::ListTasksResponse response;
  grpc::ClientContext context;
  context.AddMetadata("x-cms-assertion", token);
  context.AddMetadata("x-request-id", "req-bank-list");
  context.AddMetadata("traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto status = stub.ListTasks(&context, request, &response);
  return {status, response};
}

}  // namespace

int main() {
  if (sodium_init() < 0) {
    return 1;
  }
  const char* dsn = std::getenv("CMS_WAVE3_BANK_DSN");
  if (dsn == nullptr || dsn[0] == '\0') {
    std::cout << "bank_rpc_test: skipped (CMS_WAVE3_BANK_DSN not set)\n";
    return 0;
  }
  g_cert_dir =
      (std::filesystem::temp_directory_path() /
       ("cms_bank_rpc_" + std::to_string(static_cast<long long>(::getpid()))))
          .string();
  std::filesystem::create_directories(g_cert_dir);
  expect(run("openssl genrsa -out " + g_cert_dir + "/ca.key 2048 >/dev/null 2>&1"),
         "ca key generated");
  expect(run("openssl req -x509 -new -key " + g_cert_dir + "/ca.key -out " + g_cert_dir +
                 "/ca.crt -days 2 -subj \"/CN=cms-test-ca\" >/dev/null 2>&1"),
         "ca cert generated");
  expect(issue("srv", "cms-bank"), "server cert issued");
  expect(issue("gw", "cms-gateway"), "gateway cert issued");

  auto keypair = cms::crypto::Ed25519Keypair::generate();
  expect(keypair.has_value(), "assertion key generated");
  if (!keypair.has_value()) {
    return 1;
  }
  auto keys = std::make_shared<cms::rpc::StaticKeySource>();
  keys->add_keypair("k1", *keypair);

  auto pool_cfg = cms::rpc::make_pg_pool_config(dsn, 4, "cms-bank-rpc-test");
  expect(pool_cfg.has_value(), "pool config");
  if (!pool_cfg.has_value()) {
    return 1;
  }
  auto pool = cms::db::PgPool::create(*pool_cfg);
  expect(pool.has_value(), "pool created");
  if (!pool.has_value()) {
    return 1;
  }
  auto bank = std::make_shared<cms::bank::TaskBankService>(*pool);
  cms::bank::BankGrpcService service{bank, *pool};

  cms::rpc::RpcServerConfig config;
  config.listen_addr = "127.0.0.1:0";
  config.service_name = "bank";
  config.mtls = cms::rpc::MtlsConfig{
      .cert_path = g_cert_dir + "/srv.crt",
      .key_path = g_cert_dir + "/srv.key",
      .ca_bundle_path = g_cert_dir + "/ca.crt",
      .refresh_interval_seconds = 30,
      .allowed_peer_sans = {},
      .identity = "cms-bank",
  };
  config.key_source = keys;
  config.allowed_peer_sans = {std::string(cms::rpc::CALLER_GATEWAY_SAN)};
  cms::rpc::RpcServer server{config};
  server.register_service(&service);
  auto started = server.start();
  expect(started.has_value(), "bank gRPC server started");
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
      .expected_peer_san = "cms-bank",
      .target_service = "bank",
      .assertion_provider = nullptr,
      .default_call = {},
  });
  expect(channel.has_value(), "bank channel created");
  if (!channel.has_value()) {
    return 1;
  }
  auto stub = cms::v1::BankService::NewStub(*channel);
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  const std::string service_subject = "01950000-0000-7000-8000-000000000001";
  const std::string learner_subject = "01950000-0000-7000-8000-000000000060";
  const std::string teacher_subject = "01950000-0000-7000-8000-000000000061";
  const std::string token = mint(*keypair, now, "service", service_subject, {"content:read"});

  cms::v1::ListTracksRequest tracks_request;
  cms::v1::ListTracksResponse tracks_response;
  grpc::ClientContext tracks_context;
  tracks_context.AddMetadata("x-cms-assertion", token);
  tracks_context.AddMetadata("x-request-id", "req-bank-1");
  tracks_context.AddMetadata("traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  tracks_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto tracks_status = stub->ListTracks(&tracks_context, tracks_request, &tracks_response);
  expect(tracks_status.ok(), "authenticated ListTracks succeeds over mTLS");

  cms::v1::GetTaskRequest get_request;
  get_request.mutable_ref()->set_task_id("missing-task");
  cms::v1::GetTaskResponse get_response;
  grpc::ClientContext get_context;
  get_context.AddMetadata("x-cms-assertion", token);
  get_context.AddMetadata("x-request-id", "req-bank-2");
  get_context.AddMetadata("traceparent", "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  get_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto get_status = stub->GetTask(&get_context, get_request, &get_response);
  expect(get_status.error_code() == grpc::StatusCode::NOT_FOUND,
         "GetTask maps not_found over gRPC");

  const std::string writer_token =
      mint(*keypair, now, "service", service_subject, {"content:read", "content:write"});
  const std::string sha(64, 'a');
  const std::string hash(64, 'b');
  const std::string manifest =
      R"({"id":"rpc-task","title":{"en":"RPC Task","th":"RPC Task"},"topics":["arrays"],)"
      R"("difficulty":1200,"limits":{"time_ms":1000,"memory_used_mb":128,"memory_reserved_mb":256},)"
      R"("checker":{"kind":"token"},"origin":{"kind":"imported"},)"
      R"("allowed_languages":["cpp20","cpp23","c17","python3_cpython"],)"
      R"("statements":{"en":"Print $n$.","th":"Print $n$."}})";
  cms::v1::ImportGitTaskRequest import_request;
  import_request.set_idempotency_key("rpc-import-1");
  import_request.set_task_id("rpc-task");
  import_request.set_git_commit_sha("abc123");
  import_request.set_manifest_json(manifest);
  import_request.mutable_archive_ref()->set_bucket("cms-learn");
  import_request.mutable_archive_ref()->set_key("tasks/rpc-task/1.tar.gz");
  import_request.mutable_archive_ref()->set_sha256_hex(sha);
  import_request.mutable_archive_ref()->set_size_bytes(24);
  import_request.set_content_hash_sha256(hash);
  cms::v1::ImportGitTaskResponse import_response;
  grpc::ClientContext import_context;
  import_context.AddMetadata("x-cms-assertion", writer_token);
  import_context.AddMetadata("x-request-id", "req-bank-3");
  import_context.AddMetadata("traceparent",
                             "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  import_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto import_status =
      stub->ImportGitTask(&import_context, import_request, &import_response);
  expect(import_status.ok(), "ImportGitTask succeeds with a sized archive_ref");
  expect(import_response.ref().task_id() == "rpc-task" &&
             import_response.ref().task_version() == 1,
         "ImportGitTask returns the stored revision ref");

  cms::v1::GetTaskRequest archive_request;
  archive_request.mutable_ref()->set_task_id("rpc-task");
  archive_request.mutable_ref()->set_task_version(1);
  archive_request.set_locale(cms::v1::LOCALE_EN);
  cms::v1::GetTaskResponse archive_response;
  grpc::ClientContext archive_context;
  archive_context.AddMetadata("x-cms-assertion", writer_token);
  archive_context.AddMetadata("x-request-id", "req-bank-4");
  archive_context.AddMetadata("traceparent",
                              "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  archive_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto archive_status =
      stub->GetTask(&archive_context, archive_request, &archive_response);
  expect(archive_status.ok(), "GetTask succeeds for the imported revision");
  expect(archive_response.task().archive_ref().size_bytes() == 24 &&
             archive_response.task().archive_ref().bucket() == "cms-learn" &&
             archive_response.task().archive_ref().key() == "tasks/rpc-task/1.tar.gz" &&
             archive_response.task().archive_ref().sha256_hex() == sha,
         "GetTask returns archive_ref with the stored size_bytes");
  expect(archive_response.task().language_tokens_size() == 4 &&
             archive_response.task().language_tokens(0) == "cpp20" &&
             archive_response.task().language_tokens(1) == "cpp23" &&
             archive_response.task().language_tokens(2) == "c17" &&
             archive_response.task().language_tokens(3) == "python3_cpython",
         "GetTask returns exact language tokens preserving cpp20/cpp23/c17/python3_cpython");
  expect(archive_response.task().allowed_languages_size() == 4 &&
             archive_response.task().allowed_languages(0) == cms::v1::LANGUAGE_ID_CPP20 &&
             archive_response.task().allowed_languages(1) == cms::v1::LANGUAGE_ID_CPP23 &&
             archive_response.task().allowed_languages(2) == cms::v1::LANGUAGE_ID_C17 &&
             archive_response.task().allowed_languages(3) ==
                 cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON,
         "GetTask allowed_languages keep the same exact enum variants");

  cms::v1::ImportGitTaskRequest zero_request = import_request;
  zero_request.set_idempotency_key("rpc-import-zero");
  zero_request.set_task_id("rpc-zero-task");
  zero_request.mutable_archive_ref()->set_size_bytes(0);
  cms::v1::ImportGitTaskResponse zero_response;
  grpc::ClientContext zero_context;
  zero_context.AddMetadata("x-cms-assertion", writer_token);
  zero_context.AddMetadata("x-request-id", "req-bank-5");
  zero_context.AddMetadata("traceparent",
                           "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
  zero_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto zero_status = stub->ImportGitTask(&zero_context, zero_request, &zero_response);
  expect(zero_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "ImportGitTask rejects archive_ref.size_bytes = 0");

  cms::v1::ImportGitTaskRequest granted_request = import_request;
  granted_request.set_idempotency_key("rpc-import-granted");
  granted_request.set_task_id("rpc-granted");
  granted_request.set_manifest_json(
      R"({"id":"rpc-granted","title":{"en":"Granted Task","th":"Granted Task"},)"
      R"("topics":["arrays"],"difficulty":1300,)"
      R"("limits":{"time_ms":1000,"memory_used_mb":128,"memory_reserved_mb":256},)"
      R"("checker":{"kind":"token"},"origin":{"kind":"imported"},)"
      R"("statements":{"en":"Print $n$.","th":"Print $n$."}})");
  cms::v1::ImportGitTaskResponse granted_imported;
  {
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-6");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    expect(stub->ImportGitTask(&context, granted_request, &granted_imported).ok(),
           "ImportGitTask creates the classroom-granted fixture");
  }
  {
    auto conn = (*pool)->acquire();
    auto tx = cms::db::PgTransaction::begin(*conn);
    auto certified = tx->exec_params(
        "INSERT INTO certification_records (id, task_id, task_version, outcome, commit_id,"
        "  judge_run_id, checks_json, evidence_json)"
        " VALUES ('01950000-0000-7000-8000-0000000000f3'::uuid, 'rpc-granted', 1,"
        "         'verified', 'c1', 'r1', '[\"ok\"]'::jsonb, '{}'::jsonb)",
        {});
    expect(certified.has_value(), "certification fixture inserted");
    auto published = tx->exec_params(
        "UPDATE task_revisions SET status = 'published', certification_outcome = 'verified',"
        "  published_at = now() WHERE task_id = 'rpc-granted' AND task_version = 1",
        {});
    expect(published.has_value(), "published fixture updated");
    expect(tx->commit().has_value(), "published fixture committed");
  }
  const std::string classroom_room = "01950000-0000-7000-8000-0000000000e1";
  const std::string organization_id = "01950000-0000-7000-8000-0000000000e2";
  for (const auto& [scope_kind, scope_id] : std::vector<std::pair<std::string, std::string>>{
           {"classroom", classroom_room}, {"organization", organization_id}}) {
    cms::v1::SetVisibilityGrantRequest grant_request;
    grant_request.set_idempotency_key("rpc-grant-" + scope_kind);
    grant_request.set_task_id("rpc-granted");
    grant_request.set_scope_kind(scope_kind == "classroom"
                                     ? cms::v1::VISIBILITY_SCOPE_KIND_CLASSROOM
                                     : cms::v1::VISIBILITY_SCOPE_KIND_ORGANIZATION);
    grant_request.set_scope_id(scope_id);
    grant_request.set_allow(true);
    cms::v1::SetVisibilityGrantResponse grant_response;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-7");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    expect(stub->SetVisibilityGrant(&context, grant_request, &grant_response).ok(),
           "SetVisibilityGrant creates the scoped allow grant");
  }
  {
    cms::v1::SetVisibilityGrantRequest public_grant;
    public_grant.set_idempotency_key("rpc-grant-public");
    public_grant.set_task_id("rpc-task");
    public_grant.set_scope_kind(cms::v1::VISIBILITY_SCOPE_KIND_PUBLIC);
    public_grant.set_allow(true);
    cms::v1::SetVisibilityGrantResponse public_response;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-10");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    expect(stub->SetVisibilityGrant(&context, public_grant, &public_response).ok(),
           "public grant lets non-authors reach the draft status filter");
  }

  const std::string learner_token =
      mint(*keypair, now, "learner", learner_subject, {"content:read"});
  const std::string teacher_token =
      mint(*keypair, now, "teacher", teacher_subject, {"content:read"});

  cms::v1::GetTaskRequest draft_request;
  draft_request.mutable_ref()->set_task_id("rpc-task");
  draft_request.mutable_ref()->set_task_version(1);
  expect(call_get_task(*stub, token, draft_request).first.error_code() ==
             grpc::StatusCode::NOT_FOUND,
         "service with content:read only cannot read a draft task");
  expect(call_get_task(*stub, teacher_token, draft_request).first.error_code() ==
             grpc::StatusCode::NOT_FOUND,
         "teacher with content:read only cannot read a draft task");

  cms::v1::GetTaskRequest hinted_request;
  hinted_request.mutable_ref()->set_task_id("rpc-granted");
  hinted_request.mutable_ref()->set_task_version(1);
  hinted_request.add_classroom_ids(classroom_room);
  expect(call_get_task(*stub, learner_token, hinted_request).first.error_code() ==
             grpc::StatusCode::PERMISSION_DENIED,
         "request classroom_ids hint does not grant a learner classroom visibility");
  expect(call_get_task(*stub, teacher_token, hinted_request).first.error_code() ==
             grpc::StatusCode::PERMISSION_DENIED,
         "teacher without membership or grant cannot read a classroom-scoped task");
  cms::v1::GetTaskRequest published_request;
  published_request.mutable_ref()->set_task_id("rpc-granted");
  published_request.mutable_ref()->set_task_version(1);
  expect(call_get_task(*stub, token, published_request).first.ok(),
         "machine service with content:read can read a published task");

  cms::v1::ListTasksRequest hinted_list;
  hinted_list.add_classroom_ids(classroom_room);
  hinted_list.set_status(cms::v1::TASK_STATUS_PUBLISHED);
  const auto [hinted_list_status, hinted_list_response] =
      call_list_tasks(*stub, teacher_token, hinted_list);
  bool leaked_classroom_task = false;
  if (hinted_list_status.ok()) {
    for (const auto& task : hinted_list_response.tasks()) {
      if (task.slug() == "rpc-granted") {
        leaked_classroom_task = true;
      }
    }
  }
  expect(hinted_list_status.ok() && !leaked_classroom_task,
         "ListTasks ignores unverified classroom_ids hints");
  cms::v1::ListTasksRequest foreign_principal_list;
  foreign_principal_list.set_principal_id(learner_subject);
  expect(call_list_tasks(*stub, teacher_token, foreign_principal_list).first.error_code() ==
             grpc::StatusCode::PERMISSION_DENIED,
         "ListTasks rejects another principal's solved markers for a user actor");

  cms::v1::CheckTaskAccessRequest forged_access;
  forged_access.mutable_ref()->set_task_id("rpc-granted");
  forged_access.mutable_actor()->set_organization_id(organization_id);
  cms::v1::CheckTaskAccessResponse forged_response;
  {
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", learner_token);
    context.AddMetadata("x-request-id", "req-bank-8");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto status = stub->CheckTaskAccess(&context, forged_access, &forged_response);
    expect(status.ok() && !forged_response.allowed(),
           "CheckTaskAccess ignores a request-supplied organization_id claim");
  }
  forged_access.add_classroom_ids(classroom_room);
  {
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", learner_token);
    context.AddMetadata("x-request-id", "req-bank-9");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto status = stub->CheckTaskAccess(&context, forged_access, &forged_response);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "CheckTaskAccess rejects unverified classroom_ids hints");
  }

  cms::v1::ListTracksRequest unauth_request;
  cms::v1::ListTracksResponse unauth_response;
  grpc::ClientContext unauth_context;
  unauth_context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
  const auto unauth_status = stub->ListTracks(&unauth_context, unauth_request, &unauth_response);
  expect(unauth_status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
         "missing assertion rejected by interceptor");

  cms::v1::UpsertDraftRevisionRequest draft_req;
  draft_req.set_idempotency_key("rpc-draft-fr-1");
  draft_req.set_task_id("rpc-i18n-task");
  draft_req.set_difficulty(1200);
  draft_req.add_topic_ids("arrays");
  draft_req.set_task_kind(cms::v1::TASK_KIND_BATCH);
  draft_req.set_checker_kind(cms::v1::CHECKER_KIND_TOKEN);
  draft_req.set_origin(cms::v1::TASK_ORIGIN_ORIGINAL);
  draft_req.set_time_limit_ms(1000);
  draft_req.set_memory_used_limit_mb(128);
  draft_req.set_memory_reserved_limit_mb(256);
  draft_req.set_points(100);
  draft_req.add_allowed_languages(cms::v1::LANGUAGE_ID_CPP20);
  draft_req.mutable_archive_ref()->set_bucket("cms-learn");
  draft_req.mutable_archive_ref()->set_key("tasks/rpc-i18n-task/1.tar.gz");
  draft_req.mutable_archive_ref()->set_sha256_hex(sha);
  draft_req.mutable_archive_ref()->set_size_bytes(32);
  draft_req.set_content_hash_sha256(hash);
  auto* tr_en = draft_req.add_translations();
  tr_en->set_locale_tag("en");
  tr_en->set_title("I18n Task");
  tr_en->set_statement_markdown("English $a+b$");
  auto* tr_th = draft_req.add_translations();
  tr_th->set_locale_tag("th");
  tr_th->set_title("Thai Task");
  tr_th->set_statement_markdown("Thai $a+b$");
  auto* tr_fr = draft_req.add_translations();
  tr_fr->set_locale_tag("fr");
  tr_fr->set_title("Tache FR");
  tr_fr->set_statement_markdown("Francais $a+b$");
  {
    cms::v1::UpsertDraftRevisionResponse draft_resp;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-i18n-1");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    expect(stub->UpsertDraftRevision(&context, draft_req, &draft_resp).ok(),
           "UpsertDraftRevision stores EN/TH/FR normalized translations");
  }
  {
    cms::v1::SetVisibilityGrantRequest grant_req;
    grant_req.set_idempotency_key("rpc-grant-i18n-public");
    grant_req.set_task_id("rpc-i18n-task");
    grant_req.set_scope_kind(cms::v1::VISIBILITY_SCOPE_KIND_PUBLIC);
    grant_req.set_allow(true);
    cms::v1::SetVisibilityGrantResponse grant_resp;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-i18n-grant");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    expect(stub->SetVisibilityGrant(&context, grant_req, &grant_resp).ok(),
           "public grant allows author preview of rpc-i18n-task");
  }
  cms::v1::GetTaskRequest fr_get;
  fr_get.mutable_ref()->set_task_id("rpc-i18n-task");
  fr_get.mutable_ref()->set_task_version(1);
  fr_get.set_locale_tag("fr");
  const auto [fr_status, fr_resp] = call_get_task(*stub, writer_token, fr_get);
  expect(fr_status.ok() && fr_resp.task().statement_html().find("Francais") != std::string::npos &&
             fr_resp.task().summary().titles().find("fr") !=
                 fr_resp.task().summary().titles().end() &&
             fr_resp.task().summary().titles().at("fr") == "Tache FR",
         "GetTask honors BCP-47 locale_tag=fr and populates summary.titles");
  cms::v1::GetTaskRequest th_region_get = fr_get;
  th_region_get.set_locale_tag("th-TH");
  const auto [th_reg_status, th_reg_resp] = call_get_task(*stub, writer_token, th_region_get);
  expect(th_reg_status.ok() &&
             th_reg_resp.task().statement_html().find("Thai") != std::string::npos,
         "GetTask resolves regional tag th-TH via base tag th");
  cms::v1::GetTaskRequest bad_tag_get = fr_get;
  bad_tag_get.set_locale_tag("BAD!");
  expect(call_get_task(*stub, writer_token, bad_tag_get).first.error_code() ==
             grpc::StatusCode::INVALID_ARGUMENT,
         "GetTask rejects malformed locale_tag");

  cms::v1::ListTasksRequest fr_list;
  fr_list.set_locale_tag("fr");
  fr_list.set_search("Tache FR");
  const auto [fr_list_status, fr_list_resp] = call_list_tasks(*stub, writer_token, fr_list);
  expect(fr_list_status.ok() && fr_list_resp.tasks_size() == 1 &&
             fr_list_resp.tasks(0).titles().find("fr") != fr_list_resp.tasks(0).titles().end() &&
             fr_list_resp.tasks(0).titles().at("fr") == "Tache FR",
         "ListTasks accepts locale_tag and populates TaskSummary.titles");

  cms::v1::PreviewStatementRequest preview_req;
  preview_req.set_markdown_source(
      "Compute $x^2 + \\frac{1}{2}$ <script>alert(1)</script><p style=\"color:red\">ok</p>");
  preview_req.set_locale_tag("en");
  {
    cms::v1::PreviewStatementResponse preview_resp;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-preview-1");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto status = stub->PreviewStatement(&context, preview_req, &preview_resp);
    expect(status.ok() &&
               preview_resp.sanitized_html().find("<math display=\"inline\">") !=
                   std::string::npos &&
               preview_resp.sanitized_html().find("<script") == std::string::npos &&
               preview_resp.sanitized_html().find("style=") == std::string::npos &&
               preview_resp.warnings_size() >= 2,
           "PreviewStatement returns sanitized Native MathML with zero inline style and warnings");
  }
  {
    cms::v1::PreviewStatementResponse preview_resp;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", learner_token);
    context.AddMetadata("x-request-id", "req-bank-preview-denied");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto status = stub->PreviewStatement(&context, preview_req, &preview_resp);
    expect(status.error_code() == grpc::StatusCode::PERMISSION_DENIED,
           "PreviewStatement denies caller without content:write");
  }
  {
    cms::v1::PreviewStatementRequest bad_preview = preview_req;
    bad_preview.set_locale_tag("INVALID_TAG");
    cms::v1::PreviewStatementResponse preview_resp;
    grpc::ClientContext context;
    context.AddMetadata("x-cms-assertion", writer_token);
    context.AddMetadata("x-request-id", "req-bank-preview-bad-tag");
    context.AddMetadata("traceparent",
                        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    const auto status = stub->PreviewStatement(&context, bad_preview, &preview_resp);
    expect(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
           "PreviewStatement rejects malformed locale_tag");
  }

  (*started)->Shutdown();
  std::filesystem::remove_all(g_cert_dir);
  if (g_failures > 0) {
    std::cerr << "bank_rpc_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "bank_rpc_test: PASS\n";
  return 0;
}
