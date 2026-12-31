#include <cms/judge/s3_bundle.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include <cms/judge/archive.hpp>
#include <cms/store/garage_keys.hpp>

#include "s3_http.hpp"

namespace cms::judge::runtime {
namespace {

constexpr std::size_t MAX_ENDPOINT_BUCKET_CHARS = 255;
constexpr std::size_t MAX_OBJECT_KEY_CHARS = 1024;
constexpr std::int32_t MAX_DEADLINE_SECONDS = 3600;
constexpr unsigned NIBBLE_SHIFT = 4U;
constexpr unsigned NIBBLE_MASK = 0x0FU;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

auto hex_of(std::span<const unsigned char> bytes) -> std::string {
  auto out = std::string{};
  out.reserve(bytes.size() * 2U);
  for (const unsigned char byte : bytes) {
    out.push_back(HEX_DIGITS[static_cast<std::size_t>(byte >> NIBBLE_SHIFT)]);
    out.push_back(HEX_DIGITS[static_cast<std::size_t>(byte & NIBBLE_MASK)]);
  }
  return out;
}

auto hmac_sha256(std::span<const unsigned char> key, std::string_view data)
    -> Result<std::array<unsigned char, crypto_auth_hmacsha256_BYTES>> {
  crypto_auth_hmacsha256_state state{};
  if (crypto_auth_hmacsha256_init(&state, key.data(), key.size()) != 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "HMAC initialization failed"));
  }
  crypto_auth_hmacsha256_update(&state, reinterpret_cast<const unsigned char*>(data.data()),
                                data.size());
  auto digest = std::array<unsigned char, crypto_auth_hmacsha256_BYTES>{};
  crypto_auth_hmacsha256_final(&state, digest.data());
  return digest;
}

auto sha256_hex_of(std::string_view bytes) -> std::string {
  return cms::store::sha256_hex(bytes);
}

auto is_unreserved(unsigned char ch) -> bool {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
         ch == '-' || ch == '.' || ch == '_' || ch == '~';
}

auto encode_segment(std::string_view text, bool keep_slash) -> std::string {
  auto out = std::string{};
  for (const char raw : text) {
    const auto ch = static_cast<unsigned char>(raw);
    if (is_unreserved(ch) || (keep_slash && ch == '/')) {
      out.push_back(raw);
    } else {
      out.push_back('%');
      out.push_back(HEX_DIGITS[static_cast<std::size_t>(ch >> NIBBLE_SHIFT)]);
      out.push_back(HEX_DIGITS[static_cast<std::size_t>(ch & NIBBLE_MASK)]);
    }
  }
  return out;
}

auto utc_stamp() -> std::string {
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm utc{};
  gmtime_r(&now, &utc);
  auto stamp = std::array<char, 32>{};
  strftime(stamp.data(), stamp.size(), "%Y%m%dT%H%M%SZ", &utc);
  return std::string{stamp.data()};
}

auto validate_object_path(std::string_view bucket, std::string_view key) -> Result<void> {
  if (bucket.empty() || bucket.size() > MAX_ENDPOINT_BUCKET_CHARS) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket is empty or too long"));
  }
  for (const char ch : bucket) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_';
    if (!allowed) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket name is invalid"));
    }
  }
  if (bucket == "." || bucket == ".." || bucket.find("..") != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 bucket name is invalid"));
  }
  if (key.empty() || key.size() > MAX_OBJECT_KEY_CHARS || key.front() == '/') {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
  }
  for (const char raw : key) {
    const auto ch = static_cast<unsigned char>(raw);
    if (ch < 0x21U || ch == '?' || ch == '#' || ch == '\\') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
    }
  }
  auto segment = std::string_view{key};
  while (true) {
    const auto slash = segment.find('/');
    const auto part = slash == std::string_view::npos ? segment : segment.substr(0, slash);
    if (part.empty() || part == "." || part == "..") {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 object key is invalid"));
    }
    if (slash == std::string_view::npos) {
      break;
    }
    segment = segment.substr(slash + 1);
  }
  return {};
}

auto s3_endpoint_errors(const std::string& endpoint, std::string& errors) -> void {
  const auto scheme_end = endpoint.find("://");
  const auto has_scheme = scheme_end != std::string::npos && scheme_end != 0;
  const auto scheme = has_scheme ? endpoint.substr(0, scheme_end) : std::string{};
  if (endpoint.empty()) {
    errors += "CMS_S3_ENDPOINT is missing";
    return;
  }
  if (!has_scheme || (scheme != "http" && scheme != "https")) {
    errors += "CMS_S3_ENDPOINT must be an http:// or https:// URL";
    return;
  }
  if (endpoint.size() == scheme_end + 3 ||
      endpoint.find_first_of("?#@", scheme_end + 3) != std::string::npos) {
    errors += "CMS_S3_ENDPOINT must name a host without userinfo, query or fragment";
  }
}

}  // namespace

auto validate_s3_config(const S3Config& config) -> Result<void> {
  auto errors = std::string{};
  const auto add = [&errors](std::string_view issue) {
    if (!errors.empty()) {
      errors += "; ";
    }
    errors += issue;
  };
  auto endpoint_errors = std::string{};
  s3_endpoint_errors(config.endpoint, endpoint_errors);
  if (!endpoint_errors.empty()) {
    add(endpoint_errors);
  }
  if (config.region.empty()) {
    add("CMS_S3_REGION is missing");
  }
  if (config.access_key_id.empty()) {
    add("AWS_ACCESS_KEY_ID is missing");
  }
  if (config.secret_access_key.empty()) {
    add("AWS_SECRET_ACCESS_KEY is missing");
  }
  if (config.deadline_seconds <= 0 || config.deadline_seconds > MAX_DEADLINE_SECONDS) {
    add("CMS_S3_DEADLINE_SECONDS must be in [1, 3600]");
  }
  if (!config.ca_file.empty() &&
      (config.ca_file.front() != '/' || config.ca_file.find('\0') != std::string::npos ||
       config.ca_file.find("..") != std::string::npos)) {
    add("CMS_S3_CA_FILE must be an absolute path without '..'");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid judge S3 config: " + errors));
  }
  return {};
}

S3BundleReader::S3BundleReader(S3Config config) : config_(std::move(config)) {}

auto S3BundleReader::parse_endpoint() const -> Result<Endpoint> {
  const auto scheme_end = config_.endpoint.find("://");
  if (scheme_end == std::string::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint has no scheme"));
  }
  auto target = Endpoint{};
  target.tls = config_.endpoint.substr(0, scheme_end) == "https";
  const auto rest = std::string_view{config_.endpoint}.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  const auto authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
  target.base_path = slash == std::string_view::npos ? std::string{}
                                                     : std::string{rest.substr(slash)};
  while (!target.base_path.empty() && target.base_path.back() == '/') {
    target.base_path.pop_back();
  }
  const auto colon = authority.rfind(':');
  if (authority.starts_with('[')) {
    const auto close = authority.find(']');
    if (close == std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "S3 endpoint IPv6 host is malformed"));
    }
    target.host = std::string{authority.substr(1, close - 1)};
    if (close + 1 < authority.size() && authority[close + 1] == ':') {
      target.port = std::string{authority.substr(close + 2)};
    }
  } else if (colon != std::string_view::npos) {
    target.host = std::string{authority.substr(0, colon)};
    target.port = std::string{authority.substr(colon + 1)};
  } else {
    target.host = std::string{authority};
  }
  if (target.host.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint host is empty"));
  }
  if (target.port.empty()) {
    target.port = target.tls ? "443" : "80";
  }
  if (target.port.find_first_not_of("0123456789") != std::string::npos || target.port.size() > 5) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "S3 endpoint port is invalid"));
  }
  target.host_header = std::string{authority};
  return target;
}

auto S3BundleReader::sign_request(std::string_view method, std::string_view canonical_path,
                                  std::string_view host_header, std::string_view payload_sha256,
                                  std::string_view amz_date, std::string_view region,
                                  std::string_view access_key_id,
                                  std::string_view secret_access_key) -> std::string {
  const auto date = std::string{amz_date.substr(0, 8)};
  const auto scope = date + "/" + std::string{region} + "/s3/aws4_request";
  const auto canonical_headers = "host:" + std::string{host_header} + "\n" +
                                 "x-amz-content-sha256:" + std::string{payload_sha256} + "\n" +
                                 "x-amz-date:" + std::string{amz_date} + "\n";
  constexpr std::string_view SIGNED_HEADERS = "host;x-amz-content-sha256;x-amz-date";
  const auto canonical_request = std::string{method} + "\n" + std::string{canonical_path} + "\n\n" +
                                 canonical_headers + "\n" + std::string{SIGNED_HEADERS} + "\n" +
                                 std::string{payload_sha256};
  const auto string_to_sign = "AWS4-HMAC-SHA256\n" + std::string{amz_date} + "\n" + scope + "\n" +
                              sha256_hex_of(canonical_request);
  const auto initial_key = "AWS4" + std::string{secret_access_key};
  const auto key_bytes = std::span<const unsigned char>{
      reinterpret_cast<const unsigned char*>(initial_key.data()), initial_key.size()};
  auto k_date = hmac_sha256(key_bytes, date);
  if (!k_date.has_value()) {
    return {};
  }
  auto k_region = hmac_sha256(*k_date, region);
  if (!k_region.has_value()) {
    return {};
  }
  auto k_service = hmac_sha256(*k_region, "s3");
  if (!k_service.has_value()) {
    return {};
  }
  auto k_signing = hmac_sha256(*k_service, "aws4_request");
  if (!k_signing.has_value()) {
    return {};
  }
  auto signature = hmac_sha256(*k_signing, string_to_sign);
  if (!signature.has_value()) {
    return {};
  }
  return "AWS4-HMAC-SHA256 Credential=" + std::string{access_key_id} + "/" + scope +
         ", SignedHeaders=" + std::string{SIGNED_HEADERS} + ", Signature=" + hex_of(*signature);
}

auto S3BundleReader::read_bundle(const wire::ObjectRef& ref) -> Result<std::string> {
  if (auto valid = validate_s3_config(config_); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (auto valid = validate_object_path(ref.bucket, ref.key); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  constexpr auto MAX_BYTES = static_cast<std::uint64_t>(nsjail::MAX_ARCHIVE_BUNDLE_BYTES);
  if (ref.size_bytes < 0 || static_cast<std::uint64_t>(ref.size_bytes) > MAX_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "bundle ObjectRef exceeds the bundle size cap"));
  }
  auto target = parse_endpoint();
  if (!target.has_value()) {
    return std::unexpected(target.error());
  }
  const auto path = target->base_path + "/" + encode_segment(ref.bucket, false) + "/" +
                    encode_segment(ref.key, true);
  const auto amz_date = utc_stamp();
  const auto empty_digest = sha256_hex_of({});
  const auto authorization =
      sign_request("GET", path, target->host_header, empty_digest, amz_date, config_.region,
                   config_.access_key_id, config_.secret_access_key);
  if (authorization.empty()) {
    return std::unexpected(Error::make(ErrorCode::internal, "S3 request signing failed"));
  }
  const auto headers = std::vector<std::pair<std::string, std::string>>{
      {"Host", target->host_header},
      {"x-amz-content-sha256", empty_digest},
      {"x-amz-date", amz_date},
      {"Authorization", authorization},
  };
  auto response = detail::http_request(target->tls, target->host, target->port, "GET", path, headers,
                                       {}, static_cast<std::size_t>(nsjail::MAX_ARCHIVE_BUNDLE_BYTES),
                                       config_.deadline_seconds, config_.ca_file);
  if (!response.has_value()) {
    return std::unexpected(response.error());
  }
  if (response->status == 404) {
    return std::unexpected(Error::make(ErrorCode::not_found,
                                       "bundle not found at " + ref.bucket + "/" + ref.key));
  }
  if (response->status != 200) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "S3 GetObject refused with status " +
                                           std::to_string(response->status)));
  }
  if (response->body.size() > static_cast<std::size_t>(nsjail::MAX_ARCHIVE_BUNDLE_BYTES)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "S3 object exceeds the allowed size bound"));
  }
  return response->body;
}

}  // namespace cms::judge::runtime
