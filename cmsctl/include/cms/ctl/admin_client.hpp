#pragma once

#include <string>
#include <string_view>

#include <cms/ctl/uds_client.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>
#include <cms/rpc/mtls_metadata.hpp>

namespace cms::ctl {

inline constexpr std::string_view DEFAULT_ADMIN_ENDPOINT = "127.0.0.1:8444";
inline constexpr std::string_view DEFAULT_ADMIN_SERVER_SAN = "cms-control";

/// @brief Loopback mTLS operator client settings loaded from CMSCTL_* env vars.
struct AdminClientConfig {
  std::string endpoint{DEFAULT_ADMIN_ENDPOINT};
  cms::rpc::MtlsConfig mtls;
  std::string server_san{DEFAULT_ADMIN_SERVER_SAN};
};

/// @brief Loads CMSCTL_ADMIN_ENDPOINT, CMSCTL_MTLS_{CERT,KEY,CA}_FILE, CMSCTL_SERVER_SAN.
[[nodiscard]] auto load_admin_client_config(const cms::rpc::EnvLookup& lookup = {})
    -> Result<AdminClientConfig>;

/// @brief Calls AdminUdsService over loopback mTLS and returns a JSON envelope response.
/// @param config Endpoint, operator client certificate, and expected server SAN.
/// @param method AdminUdsService method name.
/// @param params_json JSON object with fields matching the protobuf request.
/// @param request_id Optional correlation id propagated as x-request-id.
/// @param traceparent Optional W3C traceparent metadata.
/// @return Envelope response with raw_json; transport errors return unavailable.
[[nodiscard]] auto send_admin_request(const AdminClientConfig& config, std::string_view method,
                                      std::string_view params_json,
                                      std::string_view request_id = "",
                                      std::string_view traceparent = "") -> Result<UdsResponse>;

}  // namespace cms::ctl
