#include <cms/ctl/cli.hpp>
#include <cms/ctl/admin_client.hpp>
#include <cms/ctl/uds_client.hpp>
#include <cms/rpc/mtls.hpp>
#include <cms/v1/admin_uds.grpc.pb.h>

#include <grpcpp/server_builder.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, std::string_view label) {
  if (!cond) {
    std::cerr << "FAIL: " << label << '\n';
    ++g_failures;
  }
}

void test_cli_parsing() {
  const std::vector<std::string_view> whoami_args{"cmsctl", "--socket", "/run/test.sock", "--json",
                                                  "--request-id", "req-42", "whoami"};
  const auto whoami = cms::ctl::parse_cli_args(whoami_args);
  expect(whoami.has_value() && whoami->method == "WhoAmI" && whoami->json_output &&
             whoami->socket_path == "/run/test.sock" && whoami->request_id == "req-42",
         "whoami flags parsed");

  const std::vector<std::string_view> plan_args{"cmsctl", "settings", "plan", "--desired-json",
                                                R"({"api.maintenance_mode":true})", "--summary",
                                                "enable maint"};
  const auto plan = cms::ctl::parse_cli_args(plan_args);
  expect(plan.has_value() && plan->method == "PlanConfig" &&
             plan->params_json.find("enable maint") != std::string::npos,
         "settings plan parsed");

  const std::vector<std::string_view> diff_args{"cmsctl", "settings", "diff", "--from", "1", "--to",
                                                "2"};
  const auto diff = cms::ctl::parse_cli_args(diff_args);
  expect(diff.has_value() && diff->method == "DiffConfig" &&
             diff->params_json == R"({"from_version":1,"to_version":2})",
         "settings diff parsed");

  const std::vector<std::string_view> apply_args{"cmsctl", "settings", "apply", "--plan-id", "p1",
                                                 "--expected-digest", "abc"};
  const auto apply = cms::ctl::parse_cli_args(apply_args);
  expect(apply.has_value() && apply->method == "ApplyConfig" &&
             apply->params_json.find("\"plan_id\":\"p1\"") != std::string::npos,
         "settings apply parsed");

  const std::vector<std::string_view> rb_args{"cmsctl", "settings", "rollback", "--to-version", "1",
                                              "--reason", "undo"};
  const auto rb = cms::ctl::parse_cli_args(rb_args);
  expect(rb.has_value() && rb->method == "RollbackConfig" &&
             rb->params_json.find("\"target_version\":1") != std::string::npos,
         "settings rollback parsed");

  const std::vector<std::string_view> rot_args{"cmsctl", "secrets", "rotate", "--new-master-key-id",
                                               "mk-v2"};
  const auto rot = cms::ctl::parse_cli_args(rot_args);
  expect(rot.has_value() && rot->method == "RotateSealKey" &&
             rot->params_json.find("mk-v2") != std::string::npos,
         "secrets rotate parsed");

  const std::vector<std::string_view> av_args{"cmsctl", "audit", "verify", "--from-seq", "1",
                                              "--to-seq", "5"};
  const auto av = cms::ctl::parse_cli_args(av_args);
  expect(av.has_value() && av->method == "VerifyAuditChain" &&
             av->params_json == R"({"from_seq":1,"to_seq":5})",
         "audit verify parsed");

  const std::vector<std::string_view> cp_args{"cmsctl", "audit", "checkpoint", "--up-to-seq", "3"};
  const auto cp = cms::ctl::parse_cli_args(cp_args);
  expect(cp.has_value() && cp->method == "CreateAuditCheckpoint" &&
             cp->params_json.find("\"up_to_seq\":3") != std::string::npos,
         "audit checkpoint parsed");

  const std::vector<std::string_view> health_args{"cmsctl", "health"};
  const auto health = cms::ctl::parse_cli_args(health_args);
  expect(health.has_value() && health->method == "GetServiceHealth", "health parsed");

  const std::vector<std::string_view> bad_args{"cmsctl", "bogus"};
  expect(!cms::ctl::parse_cli_args(bad_args).has_value(), "unknown command rejected");

  const std::vector<std::string_view> missing_flag{"cmsctl", "settings", "apply"};
  expect(!cms::ctl::parse_cli_args(missing_flag).has_value(),
         "settings apply without --plan-id rejected");

  const std::vector<std::string_view> mtls_args{
      "cmsctl", "--endpoint", "127.0.0.1:8444", "--cert", "/ops/tls.crt", "--key",
      "/ops/tls.key", "--ca", "/ops/ca.crt", "--server-san", "cms-control", "whoami"};
  const auto mtls = cms::ctl::parse_cli_args(mtls_args);
  expect(mtls.has_value() && mtls->admin_endpoint == "127.0.0.1:8444" &&
             mtls->cert_file == "/ops/tls.crt" && mtls->key_file == "/ops/tls.key" &&
             mtls->ca_file == "/ops/ca.crt" && mtls->server_san == "cms-control",
         "mTLS admin client flags parsed");
}

void test_admin_client_config() {
  auto lookup = [](std::string_view name) -> std::optional<std::string> {
    if (name == "CMSCTL_MTLS_CERT_FILE") {
      return "/ops/tls.crt";
    }
    if (name == "CMSCTL_MTLS_KEY_FILE") {
      return "/ops/tls.key";
    }
    if (name == "CMSCTL_MTLS_CA_FILE") {
      return "/ops/ca.crt";
    }
    return std::nullopt;
  };
  auto loaded = cms::ctl::load_admin_client_config(lookup);
  expect(loaded.has_value() && loaded->endpoint == "127.0.0.1:8444" &&
             loaded->server_san == "cms-control" &&
             loaded->mtls.cert_path == "/ops/tls.crt" &&
             loaded->mtls.key_path == "/ops/tls.key" &&
             loaded->mtls.ca_bundle_path == "/ops/ca.crt",
         "admin mTLS client config loads CMSCTL_* env with loopback default");
  auto missing = cms::ctl::load_admin_client_config(
      [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
  expect(!missing.has_value() &&
             missing.error().message.find("CMSCTL_MTLS_CERT_FILE") != std::string::npos,
         "missing CMSCTL_MTLS_CERT_FILE fails loudly naming the env var");
}

auto run_cmd(const std::string& command) -> bool { return std::system(command.c_str()) == 0; }

class TestAdminWhoAmI final : public cms::v1::AdminUdsService::Service {
 public:
  grpc::Status WhoAmI(grpc::ServerContext* context, const cms::v1::WhoAmIRequest* /*request*/,
                      cms::v1::WhoAmIResponse* response) override {
    const auto identities = context->auth_context()->GetPeerIdentity();
    if (identities.size() != 1) {
      return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "missing operator SAN");
    }
    auto* peer = response->mutable_peer();
    peer->set_operator_san(std::string{identities.front().data(), identities.front().size()});
    peer->set_authorized(true);
    peer->add_granted_caps(cms::v1::CAPABILITY_SETTINGS_READ);
    response->mutable_checked_at()->set_seconds(1798000000);
    return grpc::Status::OK;
  }
};

void test_admin_mtls_roundtrip() {
  const char* tmp_env = std::getenv("TMPDIR");
  const std::filesystem::path base =
      (tmp_env != nullptr && tmp_env[0] != '\0') ? std::filesystem::path{tmp_env}
                                                 : std::filesystem::temp_directory_path();
  const std::filesystem::path dir =
      base / ("cmsctl-mtls-" + std::to_string(static_cast<long long>(getpid())));
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  auto issue = [&](const std::string& name, const std::string& san) -> bool {
    const auto prefix = (dir / name).string();
    if (!run_cmd("openssl genrsa -out " + prefix + ".key 2048 >/dev/null 2>&1") ||
        !run_cmd("openssl req -new -key " + prefix + ".key -out " + prefix + ".csr -subj /CN=" +
                 san + " >/dev/null 2>&1")) {
      return false;
    }
    {
      std::ofstream ext{prefix + ".ext"};
      ext << "subjectAltName=DNS:" << san << "\nbasicConstraints=CA:FALSE\n";
    }
    return run_cmd("openssl x509 -req -in " + prefix + ".csr -CA " + (dir / "ca.crt").string() +
                   " -CAkey " + (dir / "ca.key").string() + " -CAcreateserial -out " + prefix +
                   ".crt -days 2 -sha256 -extfile " + prefix + ".ext >/dev/null 2>&1");
  };
  const bool ok = run_cmd("openssl genrsa -out " + (dir / "ca.key").string() +
                          " 2048 >/dev/null 2>&1") &&
                  run_cmd("openssl req -x509 -new -key " + (dir / "ca.key").string() +
                          " -out " + (dir / "ca.crt").string() +
                          " -days 2 -subj /CN=cmsctl-mtls-test-ca >/dev/null 2>&1") &&
                  issue("server", "cms-control") && issue("client", "cms-ops-ro");
  expect(ok, "cmsctl mTLS test certs generated");
  if (!ok) {
    std::filesystem::remove_all(dir, ec);
    return;
  }
  cms::rpc::MtlsConfig server_tls{
      .cert_path = (dir / "server.crt").string(),
      .key_path = (dir / "server.key").string(),
      .ca_bundle_path = (dir / "ca.crt").string(),
      .refresh_interval_seconds = 30,
      .allowed_peer_sans = {"cms-ops-ro"},
      .identity = "cms-control",
  };
  auto credentials = cms::rpc::make_server_credentials(server_tls);
  expect(credentials.has_value(), "cmsctl mTLS test server credentials built");
  if (!credentials.has_value()) {
    std::filesystem::remove_all(dir, ec);
    return;
  }
  TestAdminWhoAmI service;
  grpc::ServerBuilder builder;
  int port = 0;
  builder.AddListeningPort("127.0.0.1:0", *credentials, &port);
  builder.RegisterService(&service);
  auto server = builder.BuildAndStart();
  expect(server != nullptr && port > 0, "cmsctl mTLS test AdminUdsService server started");
  if (server != nullptr) {
    cms::ctl::AdminClientConfig config;
    config.endpoint = "127.0.0.1:" + std::to_string(port);
    config.server_san = "cms-control";
    config.mtls.cert_path = (dir / "client.crt").string();
    config.mtls.key_path = (dir / "client.key").string();
    config.mtls.ca_bundle_path = (dir / "ca.crt").string();
    config.mtls.refresh_interval_seconds = 30;
    config.mtls.allowed_peer_sans = {"cms-control"};
    config.mtls.identity = "cms-ops-ro";
    auto response = cms::ctl::send_admin_request(config, "WhoAmI", "{}", "req-mtls-1");
    expect(response.has_value() && response->ok &&
               response->raw_json.find("\"operator_san\":\"cms-ops-ro\"") != std::string::npos &&
               response->raw_json.find("\"authorized\":true") != std::string::npos,
           "cmsctl mTLS client calls AdminUdsService with per-operator certificate");
    server->Shutdown();
  }
  std::filesystem::remove_all(dir, ec);
}

void test_framing_and_missing_socket() {
  expect(!cms::ctl::encode_frame("").has_value(), "empty frame rejected");
  expect(!cms::ctl::encode_frame(std::string(cms::ctl::MAX_FRAME_BYTES + 1, 'x')).has_value(),
         "oversized frame rejected");

  const char* tmp_env = std::getenv("TMPDIR");
  const std::filesystem::path base_tmp =
      (tmp_env != nullptr && tmp_env[0] != '\0') ? std::filesystem::path{tmp_env}
                                                 : std::filesystem::temp_directory_path();
  const std::filesystem::path missing_sock =
      base_tmp / ("cmsctl-missing-" + std::to_string(getpid()) + ".sock");
  std::error_code ec;
  std::filesystem::remove(missing_sock, ec);

  cms::ctl::UdsClientConfig cfg;
  cfg.socket_path = missing_sock.string();
  const auto failed = cms::ctl::send_request(cfg, "WhoAmI", "{}");
  expect(!failed.has_value() && failed.error().code == cms::ErrorCode::unavailable,
         "missing socket fails loudly with unavailable");
}

void test_loopback_uds() {
  const char* tmp_env = std::getenv("TMPDIR");
  const std::filesystem::path base_tmp =
      (tmp_env != nullptr && tmp_env[0] != '\0') ? std::filesystem::path{tmp_env}
                                                 : std::filesystem::temp_directory_path();
  const std::filesystem::path sock_path =
      base_tmp / ("cmsctl-loopback-" + std::to_string(getpid()) + ".sock");
  std::error_code ec;
  std::filesystem::remove(sock_path, ec);

  const int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  expect(listen_fd >= 0, "loopback listen socket created");
  if (listen_fd < 0) {
    return;
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  const std::string sock_str = sock_path.string();
  std::memcpy(addr.sun_path, sock_str.data(), sock_str.size());
  expect(bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0,
         "loopback bound");
  expect(listen(listen_fd, 4) == 0, "loopback listening");

  std::string captured_request;
  std::thread server_thread([listen_fd, &captured_request]() {
    const int client_fd = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
    if (client_fd < 0) {
      return;
    }
    const auto req = cms::ctl::read_frame(client_fd);
    if (req.has_value()) {
      captured_request = *req;
    }
    const auto sent_ok = cms::ctl::write_frame(
        client_fd,
        R"({"ok":true,"request_id":"req-loop-1","traceparent":"00-11111111111111111111111111111111-2222222222222222-01","result":{"peer":{"authorized":true}}})");
    if (!sent_ok.has_value()) {
      close(client_fd);
      return;
    }
    close(client_fd);

    const int err_client = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
    if (err_client >= 0) {
      const auto err_req = cms::ctl::read_frame(err_client);
      if (err_req.has_value()) {
        const auto sent_err = cms::ctl::write_frame(
            err_client,
            R"({"ok":false,"request_id":"req-loop-2","error":{"code":"permission_denied","message":"denied"}})");
        if (!sent_err.has_value()) {
          close(err_client);
          return;
        }
      }
      close(err_client);
    }
  });

  cms::ctl::UdsClientConfig cfg;
  cfg.socket_path = sock_str;
  const auto ok_resp = cms::ctl::send_request(cfg, "WhoAmI", "{}", "req-loop-1");
  expect(ok_resp.has_value() && ok_resp->ok && ok_resp->request_id == "req-loop-1",
         "loopback ok response parsed");

  const auto err_resp = cms::ctl::send_request(cfg, "PlanConfig", "{}", "req-loop-2");
  expect(err_resp.has_value() && !err_resp->ok && err_resp->error_code == "permission_denied",
         "loopback error response parsed");

  server_thread.join();
  close(listen_fd);
  std::filesystem::remove(sock_path, ec);

  expect(captured_request.find("\"method\":\"WhoAmI\"") != std::string::npos &&
             captured_request.find("\"request_id\":\"req-loop-1\"") != std::string::npos,
         "loopback server received expected framed JSON request");
}

}  // namespace

int main() {
  test_cli_parsing();
  test_admin_client_config();
  test_admin_mtls_roundtrip();
  test_framing_and_missing_socket();
  test_loopback_uds();
  if (g_failures > 0) {
    std::cerr << "cmsctl_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "cmsctl_test: PASS\n";
  return 0;
}
