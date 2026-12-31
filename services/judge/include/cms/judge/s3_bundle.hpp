#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/judge/worker.hpp>

namespace cms::judge::runtime {

/// @brief Garage/S3-compatible endpoint and credentials used to read judge bundles.
struct S3Config {
  std::string endpoint;
  std::string region{"us-east-1"};
  std::string access_key_id;
  std::string secret_access_key;
  /// @brief Total wall-clock budget for one object request (connect, send, TLS, receive).
  std::int32_t deadline_seconds{30};
  /// @brief Optional absolute path to a PEM CA bundle for TLS verification.
  std::string ca_file;
};

/// @brief Validates the S3 env-derived configuration, naming every invalid key, without echoing secrets.
[[nodiscard]] auto validate_s3_config(const S3Config& config) -> Result<void>;

/// @brief Content-addressed S3 reader implementing the worker's BundleReader seam.
///
/// Each ObjectRef carries its own bucket and key; the reader signs every GET with AWS Signature
/// Version 4 and enforces the archive bundle byte cap. Size and SHA-256 are verified by the worker.
class S3BundleReader final : public nsjail::BundleReader {
 public:
  explicit S3BundleReader(S3Config config);

  [[nodiscard]] auto read_bundle(const wire::ObjectRef& ref) -> Result<std::string> override;

  /// @brief Builds the SigV4 Authorization header for a request; exposed for deterministic tests.
  [[nodiscard]] static auto sign_request(std::string_view method, std::string_view canonical_path,
                                         std::string_view host_header,
                                         std::string_view payload_sha256,
                                         std::string_view amz_date, std::string_view region,
                                         std::string_view access_key_id,
                                         std::string_view secret_access_key) -> std::string;

 private:
  struct Endpoint {
    bool tls{false};
    std::string host;
    std::string port;
    std::string host_header;
    std::string base_path;
  };

  [[nodiscard]] auto parse_endpoint() const -> Result<Endpoint>;

  S3Config config_;
};

}  // namespace cms::judge::runtime
