#include <cms/store/garage_keys.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <sodium.h>

namespace cms::store {
namespace {

constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

void append_issue(std::string& errors, std::string_view issue) {
  if (!errors.empty()) {
    errors.append("; ");
  }
  errors.append(issue);
}

auto has_windows_drive_prefix(std::string_view path) noexcept -> bool {
  return path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
         path[1] == ':';
}

}  // namespace

auto validate_garage_config(const GarageConfig& config) -> Result<void> {
  std::string errors;
  if (config.endpoint.empty()) {
    append_issue(errors, "endpoint is missing");
  }
  if (config.region.empty()) {
    append_issue(errors, "region is missing");
  }
  if (config.bucket.empty()) {
    append_issue(errors, "bucket is missing");
  }
  if (config.access_key_id.empty()) {
    append_issue(errors, "access_key_id is missing");
  }
  if (config.secret_access_key.empty()) {
    append_issue(errors, "secret_access_key is missing");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid Garage config: " + errors));
  }
  return {};
}

auto sha256_hex(std::span<const std::uint8_t> bytes) -> std::string {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), bytes.empty() ? nullptr : bytes.data(), bytes.size());
  std::string hex;
  hex.reserve(SHA256_HEX_LENGTH);
  for (const unsigned char byte : digest) {
    hex.push_back(HEX_DIGITS[(static_cast<unsigned int>(byte) >> 4U) & 0x0FU]);
    hex.push_back(HEX_DIGITS[static_cast<unsigned int>(byte) & 0x0FU]);
  }
  return hex;
}

auto sha256_hex(std::string_view bytes) -> std::string {
  return sha256_hex(std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
}

auto is_valid_sha256_hex(std::string_view digest) noexcept -> bool {
  if (digest.size() != SHA256_HEX_LENGTH) {
    return false;
  }
  for (const char ch : digest) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

auto verify_digest(std::span<const std::uint8_t> bytes, std::string_view expected_digest) noexcept
    -> bool {
  if (!is_valid_sha256_hex(expected_digest)) {
    return false;
  }
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), bytes.empty() ? nullptr : bytes.data(), bytes.size());
  std::array<char, SHA256_HEX_LENGTH> computed{};
  for (std::size_t i = 0; i < digest.size(); ++i) {
    const unsigned int byte = digest[i];
    computed[i * 2] = HEX_DIGITS[(byte >> 4U) & 0x0FU];
    computed[(i * 2) + 1] = HEX_DIGITS[byte & 0x0FU];
  }
  return sodium_memcmp(computed.data(), expected_digest.data(), SHA256_HEX_LENGTH) == 0;
}

auto verify_digest(std::string_view bytes, std::string_view expected_digest) noexcept -> bool {
  return verify_digest(
      std::span<const std::uint8_t>{reinterpret_cast<const std::uint8_t*>(bytes.data()),
                                    bytes.size()},
      expected_digest);
}

auto format_content_addressed_key(std::string_view digest) -> Result<std::string> {
  if (!is_valid_sha256_hex(digest)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "content-addressed digest must be 64 lowercase hex characters"));
  }
  std::string key;
  key.reserve(7 + 3 + 3 + SHA256_HEX_LENGTH);
  key.append("sha256/");
  key.append(digest.substr(0, 2));
  key.push_back('/');
  key.append(digest.substr(2, 2));
  key.push_back('/');
  key.append(digest);
  return key;
}

auto validate_archive_entry(const ArchiveEntry& entry, std::uint64_t& cumulative_bytes,
                            std::uint64_t max_total_bytes) -> Result<void> {
  if (entry.is_symlink) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "archive symlink entries are forbidden"));
  }
  if (entry.path.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "archive entry path must be non-empty"));
  }
  if (entry.path.find('\0') != std::string::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "archive entry path contains null byte"));
  }
  if (entry.path.front() == '/' || entry.path.front() == '\\' ||
      has_windows_drive_prefix(entry.path)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "archive entry path must be relative"));
  }

  std::size_t start = 0;
  while (start <= entry.path.size()) {
    const auto next = entry.path.find_first_of("/\\", start);
    const auto segment = next == std::string::npos
                             ? std::string_view{entry.path}.substr(start)
                             : std::string_view{entry.path}.substr(start, next - start);
    if (segment == "..") {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "archive entry path traversal rejected"));
    }
    if (next == std::string::npos) {
      break;
    }
    start = next + 1;
  }

  if (entry.uncompressed_size_bytes > max_total_bytes ||
      cumulative_bytes > max_total_bytes - entry.uncompressed_size_bytes) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "archive exceeds maximum cumulative uncompressed size"));
  }
  cumulative_bytes += entry.uncompressed_size_bytes;
  return {};
}

}  // namespace cms::store
