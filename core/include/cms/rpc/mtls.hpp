#pragma once

#include <memory>

#include <grpcpp/security/credentials.h>
#include <grpcpp/security/server_credentials.h>

#include <cms/error.hpp>
#include <cms/rpc/mtls_metadata.hpp>

namespace cms::rpc {

/// @brief Validates certificate, key and CA files plus refresh bounds without requiring a SAN allowlist.
[[nodiscard]] auto validate_mtls_file_config(const MtlsConfig& config) -> Result<void>;

/// @brief Builds server credentials from a FileWatcherCertificateProvider requiring verified client certs.
[[nodiscard]] auto make_server_credentials(const MtlsConfig& config)
    -> Result<std::shared_ptr<grpc::ServerCredentials>>;

/// @brief Builds client channel credentials presenting the identity cert and verifying the server CA.
[[nodiscard]] auto make_channel_credentials(const MtlsConfig& config)
    -> Result<std::shared_ptr<grpc::ChannelCredentials>>;

}  // namespace cms::rpc
