#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/bus/nats_bus.hpp>
#include <cms/error.hpp>

namespace cms::submission {

/// @brief Connection parameters parsed from CMS_NATS_URL and TLS environment variables.
struct NatsConfig {
  std::string host;
  std::string port{"4222"};
  std::string username;
  std::string password;
  std::string client_name{"cms-submission"};
  bool tls{false};
  std::string tls_ca_file;
  std::string tls_cert_file;
  std::string tls_key_file;
  std::string tls_server_name;
};

/// @brief Parses nats:// or tls:// [user:pass@]host[:port] and validates the host and port.
[[nodiscard]] auto parse_nats_url(std::string_view url,
                                  std::string_view client_name = "cms-submission")
    -> Result<NatsConfig>;

/// @brief Loads CMS_NATS_URL (required), optional CMS_NATS_CLIENT_NAME, and TLS CA/cert/key paths.
[[nodiscard]] auto load_nats_config_from_env() -> Result<NatsConfig>;

/// @brief Converts parsed environment settings into the shared core NATS client configuration.
[[nodiscard]] auto to_nats_client_config(const NatsConfig& config) -> cms::bus::NatsClientConfig;

}  // namespace cms::submission
