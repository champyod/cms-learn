#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <cms/ctl/uds_client.hpp>
#include <cms/error.hpp>

namespace cms::ctl {

/// @brief Parsed command-line invocation ready to dispatch over the admin UDS socket.
struct ParsedCommand {
  std::string socket_path{DEFAULT_ADMIN_SOCKET_PATH};
  std::string admin_endpoint;
  std::string cert_file;
  std::string key_file;
  std::string ca_file;
  std::string server_san;
  bool json_output{false};
  bool show_help{false};
  bool show_version{false};
  std::string request_id;
  std::string traceparent;
  std::string method;
  std::string params_json{"{}"};
};

/// @brief Returns human-readable usage text for `cmsctl`.
/// @return Usage string.
[[nodiscard]] auto usage_text() -> std::string_view;

/// @brief Parses `cmsctl` argv strictly, rejecting unknown flags or missing required arguments.
/// @param args Command-line tokens including argv[0].
/// @return ParsedCommand or invalid_argument error.
[[nodiscard]] auto parse_cli_args(std::span<const std::string_view> args) -> Result<ParsedCommand>;

}  // namespace cms::ctl
