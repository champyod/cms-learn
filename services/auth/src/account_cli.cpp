#include <cms/auth/account_cli.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <sodium.h>

#include <cms/error.hpp>
#include <cms/rpc/client.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace cms::auth {
namespace {

constexpr std::string_view LOCAL_ENDPOINT = "127.0.0.1:8443";
constexpr std::string_view LOCAL_SERVER_SAN = "cms-auth";
constexpr std::int32_t PAGE_SIZE = 200;
constexpr std::int64_t RPC_DEADLINE_SECONDS = 10;

auto env_or(std::string_view name, std::string_view fallback) -> std::string {
  const std::string key{name};
  const char* value = std::getenv(key.c_str());
  return (value != nullptr && value[0] != '\0') ? std::string(value) : std::string(fallback);
}

auto random_hex(std::size_t bytes) -> std::string {
  constexpr std::array<char, 16> HEX{'0', '1', '2', '3', '4', '5', '6', '7',
                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string raw(bytes, '\0');
  randombytes_buf(raw.data(), raw.size());
  std::string out;
  out.reserve(bytes * 2U);
  for (const char ch : raw) {
    const auto byte = static_cast<unsigned char>(ch);
    out.push_back(HEX[(byte >> 4U) & 0x0FU]);
    out.push_back(HEX[byte & 0x0FU]);
  }
  return out;
}

auto make_stub() -> cms::Result<std::unique_ptr<cms::v1::AuthService::Stub>> {
  cms::rpc::MtlsConfig mtls;
  mtls.cert_path = env_or("CMS_MTLS_CERT_FILE", "/var/lib/cms-learn/tls/current/tls.crt");
  mtls.key_path = env_or("CMS_MTLS_KEY_FILE", "/var/lib/cms-learn/tls/current/tls.key");
  mtls.ca_bundle_path = env_or("CMS_MTLS_CA_FILE", "/var/lib/cms-learn/tls/current/ca.crt");
  mtls.identity = env_or("CMS_MTLS_IDENTITY", LOCAL_SERVER_SAN);
  mtls.refresh_interval_seconds = 600;
  mtls.allowed_peer_sans = {std::string{LOCAL_SERVER_SAN}};
  cms::rpc::ChannelConfig config;
  config.target = std::string{LOCAL_ENDPOINT};
  config.mtls = mtls;
  config.expected_peer_san = std::string{LOCAL_SERVER_SAN};
  config.target_service = "auth";
  config.assertion_provider = nullptr;
  auto channel = cms::rpc::make_channel(config);
  if (!channel) {
    return std::unexpected(channel.error());
  }
  return cms::v1::AuthService::NewStub(*channel);
}

void stamp(grpc::ClientContext& context) {
  context.AddMetadata("x-request-id", random_hex(16));
  context.AddMetadata("traceparent", "00-" + random_hex(16) + "-" + random_hex(8) + "-01");
  context.set_deadline(std::chrono::system_clock::now() +
                       std::chrono::seconds(RPC_DEADLINE_SECONDS));
}

struct CreateArgs {
  std::string email;
  std::string username;
  std::string role{"student"};
};

auto parse_create_args(int argc, char** argv) -> cms::Result<CreateArgs> {
  CreateArgs out;
  for (int index = 2; index < argc; ++index) {
    const std::string_view flag = argv[index];
    if (index + 1 >= argc) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "missing value for " + std::string(flag)));
    }
    const std::string value = argv[++index];
    if (flag == "--email") {
      out.email = value;
    } else if (flag == "--username") {
      out.username = value;
    } else if (flag == "--role") {
      out.role = value;
    } else {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unknown flag: " + std::string(flag)));
    }
  }
  if (out.email.empty() || out.username.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "--email and --username are required"));
  }
  if (out.role == "student") {
    out.role = "learner";
  }
  return out;
}

auto proto_role(std::string_view role) -> std::optional<cms::v1::AccountRole> {
  if (role == "learner") {
    return cms::v1::ACCOUNT_ROLE_LEARNER;
  }
  if (role == "teacher") {
    return cms::v1::ACCOUNT_ROLE_TEACHER;
  }
  if (role == "admin") {
    return cms::v1::ACCOUNT_ROLE_ADMIN;
  }
  return std::nullopt;
}

auto read_password() -> std::string {
  std::string password;
  std::getline(std::cin, password);
  if (!password.empty() && password.back() == '\r') {
    password.pop_back();
  }
  return password;
}

auto create_account_cli(cms::v1::AuthService::Stub& stub, int argc, char** argv) -> int {
  auto args = parse_create_args(argc, argv);
  if (!args) {
    std::cerr << "cms_auth: " << args.error().message << '\n';
    return 2;
  }
  auto role = proto_role(args->role);
  if (!role) {
    std::cerr << "cms_auth: --role must be student, teacher or admin\n";
    return 2;
  }
  std::string password = read_password();
  cms::v1::CreateAccountRequest request;
  request.set_email(args->email);
  request.set_username(args->username);
  request.set_role(*role);
  request.set_password(password);
  cms::v1::CreateAccountResponse response;
  grpc::ClientContext context;
  stamp(context);
  const auto status = stub.CreateAccount(&context, request, &response);
  sodium_memzero(password.data(), password.size());
  if (!status.ok()) {
    std::cerr << "cms_auth: " << cms::rpc::from_grpc_status(status).message << '\n';
    return 1;
  }
  std::cout << response.principal_id() << '\n';
  return 0;
}

auto role_text(cms::v1::AccountRole role) -> std::string_view {
  switch (role) {
    case cms::v1::ACCOUNT_ROLE_LEARNER:
      return "student";
    case cms::v1::ACCOUNT_ROLE_TEACHER:
      return "teacher";
    case cms::v1::ACCOUNT_ROLE_ADMIN:
      return "admin";
    default:
      return "unknown";
  }
}

auto status_text(cms::v1::PrincipalStatus status) -> std::string_view {
  switch (status) {
    case cms::v1::PRINCIPAL_STATUS_PENDING:
      return "pending";
    case cms::v1::PRINCIPAL_STATUS_ACTIVE:
      return "active";
    case cms::v1::PRINCIPAL_STATUS_SUSPENDED:
      return "suspended";
    case cms::v1::PRINCIPAL_STATUS_CLOSED:
      return "closed";
    default:
      return "unknown";
  }
}

auto list_accounts_cli(cms::v1::AuthService::Stub& stub) -> int {
  std::string page_token;
  for (;;) {
    cms::v1::ListAccountsRequest request;
    request.mutable_page()->set_page_size(PAGE_SIZE);
    request.mutable_page()->set_page_token(page_token);
    cms::v1::ListAccountsResponse response;
    grpc::ClientContext context;
    stamp(context);
    const auto status = stub.ListAccounts(&context, request, &response);
    if (!status.ok()) {
      std::cerr << "cms_auth: " << cms::rpc::from_grpc_status(status).message << '\n';
      return 1;
    }
    for (const auto& account : response.accounts()) {
      std::cout << role_text(account.role()) << '\t' << status_text(account.status()) << '\t'
                << account.email() << '\t' << account.display_name() << '\t'
                << account.principal_id() << '\n';
    }
    if (!response.page_info().has_more() || response.page_info().next_page_token().empty()) {
      break;
    }
    page_token = response.page_info().next_page_token();
  }
  return 0;
}

}  // namespace

auto run_account_cli(int argc, char** argv) -> int {
  const std::string_view command = argv[1];
  if (command != "create-account" && command != "list-accounts") {
    std::cerr << "usage: cms_auth (create-account --email EMAIL --username NAME --role ROLE |"
                 " list-accounts)\n";
    return 2;
  }
  auto stub = make_stub();
  if (!stub) {
    std::cerr << "cms_auth: " << stub.error().message << '\n';
    return 1;
  }
  if (command == "create-account") {
    return create_account_cli(**stub, argc, argv);
  }
  return list_accounts_cli(**stub);
}

}  // namespace cms::auth
