#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <cms/error.hpp>
#include <cms/submission/submission_store.hpp>

namespace cms::submission {

/// @brief Garage/S3-compatible endpoint and credential for immutable submission source objects.
struct S3SourceStoreConfig {
  std::string endpoint;
  std::string ca_file;
  std::string region;
  std::string access_key_id;
  std::string secret_access_key;
  /// @brief Total wall-clock budget for one object request (connect, send, TLS, receive).
  std::int32_t deadline_seconds{30};
};

/// @brief Validates endpoint shape, credential presence and the request deadline without echoing the secret.
[[nodiscard]] auto validate_s3_source_store_config(const S3SourceStoreConfig& config)
    -> Result<void>;

/// @brief Loads the S3 source store configuration from CMS_S3_ENDPOINT, optional CMS_S3_CA_FILE,
///        CMS_S3_REGION (default us-east-1), CMS_S3_DEADLINE_SECONDS (default 30),
///        AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY.
[[nodiscard]] auto load_s3_source_store_config() -> Result<S3SourceStoreConfig>;

/// @brief Content-addressed S3 adapter implementing the submission source write and read seams.
///
/// Writes are signed with AWS Signature Version 4 and read back to verify the stored bytes still
/// hash to the recorded SHA-256. No test double: production always uses this adapter.
class S3SourceObjectStore final : public SourceObjectStore, public SourceObjectReader {
 public:
  struct Target {
    bool tls{false};
    std::string host;
    std::string port;
    std::string host_header;
    std::string base_path;
  };

  explicit S3SourceObjectStore(S3SourceStoreConfig config);

  [[nodiscard]] auto write_source(std::string_view bucket, std::string_view key,
                                  std::string_view bytes, std::string_view sha256_hex)
      -> Result<void> override;

  [[nodiscard]] auto read_source(std::string_view bucket, std::string_view key,
                                 std::string_view sha256_hex, std::size_t max_bytes)
      -> Result<std::string> override;

  /// @brief HEAD-stat the object and return Content-Length without downloading the body.
  [[nodiscard]] auto object_size(std::string_view bucket, std::string_view key,
                                 std::size_t max_bytes) -> Result<std::int64_t> override;

  /// @brief Deletes an object; a missing object is treated as already deleted.
  [[nodiscard]] auto delete_object(std::string_view bucket, std::string_view key) -> Result<void>;

  /// @brief Builds the SigV4 Authorization header for a request; exposed for deterministic tests.
  [[nodiscard]] static auto sign_request(std::string_view method, std::string_view canonical_path,
                                         std::string_view host_header,
                                         std::string_view payload_sha256,
                                         std::string_view amz_date, std::string_view region,
                                         std::string_view access_key_id,
                                         std::string_view secret_access_key) -> std::string;

 private:
  [[nodiscard]] auto parse_target() const -> Result<Target>;

  S3SourceStoreConfig config_;
};

}  // namespace cms::submission
