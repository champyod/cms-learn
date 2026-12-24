#include <cms/rpc/mtls.hpp>

#include <memory>
#include <string>

#include <grpcpp/security/tls_certificate_provider.h>
#include <grpcpp/security/tls_credentials_options.h>

namespace cms::rpc {
namespace {

auto validate_files_only(const MtlsConfig& config) -> Result<void> {
  MtlsConfig copy = config;
  if (copy.allowed_peer_sans.empty()) {
    copy.allowed_peer_sans.emplace_back("cms-gateway");
  }
  return validate_mtls_config(copy);
}

auto make_provider(const MtlsConfig& config)
    -> std::shared_ptr<grpc::experimental::FileWatcherCertificateProvider> {
  const auto interval = static_cast<unsigned int>(config.refresh_interval_seconds);
  return std::make_shared<grpc::experimental::FileWatcherCertificateProvider>(
      config.key_path, config.cert_path, config.ca_bundle_path, interval);
}

}  // namespace

auto validate_mtls_file_config(const MtlsConfig& config) -> Result<void> {
  const auto valid = validate_files_only(config);
  if (!valid) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, valid.error().message));
  }
  return {};
}

auto make_server_credentials(const MtlsConfig& config)
    -> Result<std::shared_ptr<grpc::ServerCredentials>> {
  if (auto valid = validate_mtls_file_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  auto provider = make_provider(config);
  grpc::experimental::TlsServerCredentialsOptions options(provider);
  options.set_cert_request_type(GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY);
  options.watch_root_certs();
  options.watch_identity_key_cert_pairs();
  options.set_root_cert_name("");
  options.set_identity_cert_name("");
  auto credentials = grpc::experimental::TlsServerCredentials(options);
  if (!credentials) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to build mTLS server credentials"));
  }
  return credentials;
}

auto make_channel_credentials(const MtlsConfig& config)
    -> Result<std::shared_ptr<grpc::ChannelCredentials>> {
  if (auto valid = validate_mtls_file_config(config); !valid) {
    return std::unexpected(valid.error());
  }
  auto provider = make_provider(config);
  grpc::experimental::TlsChannelCredentialsOptions options;
  options.set_certificate_provider(provider);
  options.set_verify_server_certs(true);
  options.watch_root_certs();
  options.watch_identity_key_cert_pairs();
  options.set_root_cert_name("");
  options.set_identity_cert_name("");
  auto credentials = grpc::experimental::TlsCredentials(options);
  if (!credentials) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "failed to build mTLS channel credentials"));
  }
  return credentials;
}

}  // namespace cms::rpc
