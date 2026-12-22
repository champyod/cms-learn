#include <cms/ctl/cli.hpp>
#include <cms/ctl/uds_client.hpp>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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
  test_framing_and_missing_socket();
  test_loopback_uds();
  if (g_failures > 0) {
    std::cerr << "cmsctl_test: " << g_failures << " failure(s)\n";
    return 1;
  }
  std::cout << "cmsctl_test: PASS\n";
  return 0;
}
