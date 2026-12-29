#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

#include <cms/ctl/admin_client.hpp>
#include <cms/ctl/cli.hpp>
#include <cms/ctl/uds_client.hpp>

int main(int argc, char** argv) {
  std::vector<std::string_view> args;
  args.reserve(static_cast<std::size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }

  const auto parsed = cms::ctl::parse_cli_args(args);
  if (!parsed.has_value()) {
    std::cerr << "cmsctl: " << parsed.error().message << '\n';
    return 2;
  }
  if (parsed->show_help) {
    std::cout << cms::ctl::usage_text();
    return 0;
  }
  if (parsed->show_version) {
    std::cout << "cmsctl 0.2.0\n";
    return 0;
  }

  auto lookup = [&parsed](std::string_view name) -> std::optional<std::string> {
    if (name == "CMSCTL_ADMIN_ENDPOINT" && !parsed->admin_endpoint.empty()) {
      return parsed->admin_endpoint;
    }
    if (name == "CMSCTL_MTLS_CERT_FILE" && !parsed->cert_file.empty()) {
      return parsed->cert_file;
    }
    if (name == "CMSCTL_MTLS_KEY_FILE" && !parsed->key_file.empty()) {
      return parsed->key_file;
    }
    if (name == "CMSCTL_MTLS_CA_FILE" && !parsed->ca_file.empty()) {
      return parsed->ca_file;
    }
    if (name == "CMSCTL_SERVER_SAN" && !parsed->server_san.empty()) {
      return parsed->server_san;
    }
    const std::string key{name};
    const char* raw = std::getenv(key.c_str());
    if (raw == nullptr || raw[0] == '\0') {
      return std::nullopt;
    }
    return std::string(raw);
  };
  auto config = cms::ctl::load_admin_client_config(lookup);
  if (!config.has_value()) {
    std::cerr << "cmsctl: " << config.error().message << '\n';
    return 2;
  }
  const auto response = cms::ctl::send_admin_request(*config, parsed->method, parsed->params_json,
                                                     parsed->request_id, parsed->traceparent);
  if (!response.has_value()) {
    std::cerr << "cmsctl: " << response.error().message << '\n';
    return 1;
  }
  if (!response->ok) {
    if (parsed->json_output) {
      std::cerr << response->raw_json << '\n';
    } else {
      std::cerr << "cmsctl: error [" << response->error_code << "] " << response->error_message
                << '\n';
    }
    return 1;
  }
  std::cout << response->raw_json << '\n';
  return 0;
}
