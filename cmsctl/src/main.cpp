#include <iostream>
#include <string_view>
#include <vector>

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

  cms::ctl::UdsClientConfig cfg;
  cfg.socket_path = parsed->socket_path;

  const auto response = cms::ctl::send_request(cfg, parsed->method, parsed->params_json,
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
