#include <cms/rpc/mtls_metadata.hpp>

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace cms::rpc {
namespace {

void append_issue(std::string& errors, std::string_view issue) {
  if (!errors.empty()) {
    errors.append("; ");
  }
  errors.append(issue);
}

void validate_non_empty_file(std::string_view key, std::string_view path_text,
                             std::string& errors) {
  if (path_text.empty()) {
    append_issue(errors, std::string{key} + " is missing");
    return;
  }
  const std::filesystem::path path{path_text};
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec || !exists) {
    append_issue(errors, std::string{key} + " file does not exist");
    return;
  }
  const bool is_file = std::filesystem::is_regular_file(path, ec);
  if (ec || !is_file) {
    append_issue(errors, std::string{key} + " is not a regular file");
    return;
  }
  const auto file_size = std::filesystem::file_size(path, ec);
  if (ec || file_size == 0) {
    append_issue(errors, std::string{key} + " file is empty");
  }
}

}  // namespace

auto validate_mtls_config(const MtlsConfig& config) -> Result<void> {
  std::string errors;
  validate_non_empty_file("cert_path", config.cert_path, errors);
  validate_non_empty_file("key_path", config.key_path, errors);
  validate_non_empty_file("ca_bundle_path", config.ca_bundle_path, errors);

  if (config.refresh_interval_seconds < MIN_REFRESH_INTERVAL_SECONDS ||
      config.refresh_interval_seconds > MAX_REFRESH_INTERVAL_SECONDS) {
    append_issue(errors, "refresh_interval_seconds must be in [30, 3600]");
  }
  if (config.allowed_peer_sans.empty()) {
    append_issue(errors, "allowed_peer_sans must contain at least one SAN");
  } else {
    for (const auto& san : config.allowed_peer_sans) {
      if (san.empty()) {
        append_issue(errors, "allowed_peer_sans must not contain empty entries");
        break;
      }
    }
  }

  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid mTLS config: " + errors));
  }
  return {};
}

auto is_peer_san_allowed(std::string_view peer_san,
                         std::span<const std::string> allowed_peer_sans) noexcept -> bool {
  if (peer_san.empty()) {
    return false;
  }
  for (const auto& entry : allowed_peer_sans) {
    if (entry == peer_san) {
      return true;
    }
  }
  return false;
}

auto validate_rpc_metadata(const RpcMetadata& metadata) -> Result<void> {
  std::string errors;
  if (metadata.assertion.empty()) {
    append_issue(errors, std::string{METADATA_ASSERTION} + " is missing");
  }
  if (metadata.request_id.empty()) {
    append_issue(errors, std::string{METADATA_REQUEST_ID} + " is missing");
  }
  if (metadata.traceparent.empty()) {
    append_issue(errors, std::string{METADATA_TRACEPARENT} + " is missing");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid RPC metadata: " + errors));
  }
  return {};
}

auto verify_peer_san_binding(std::string_view mtls_peer_san, std::string_view assertion_peer_san,
                             std::span<const std::string> allowed_peer_sans) -> Result<void> {
  if (mtls_peer_san.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "verified mTLS peer SAN is empty"));
  }
  if (!is_peer_san_allowed(mtls_peer_san, allowed_peer_sans)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "mTLS peer SAN is not in allowlist"));
  }
  if (assertion_peer_san.empty() || assertion_peer_san != mtls_peer_san) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "x-cms-assertion peer_san does not match verified mTLS peer SAN"));
  }
  return {};
}

}  // namespace cms::rpc
