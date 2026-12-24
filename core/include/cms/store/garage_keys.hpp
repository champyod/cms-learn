#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::store {

inline constexpr std::size_t SHA256_DIGEST_BYTES = 32;
inline constexpr std::size_t SHA256_HEX_LENGTH = 64;
inline constexpr std::uint64_t DEFAULT_MAX_ARCHIVE_BYTES = 512ULL * 1024ULL * 1024ULL;

/// @brief Fail-loud Garage S3 configuration without defaults.
struct GarageConfig {
  std::string endpoint;
  std::string region;
  std::string bucket;
  std::string access_key_id;
  std::string secret_access_key;
  bool force_path_style{true};
};

/// @brief Archive member metadata checked against zip-slip, symlink, and bomb attacks.
struct ArchiveEntry {
  std::string path;
  std::uint64_t uncompressed_size_bytes{0};
  bool is_symlink{false};
};

/// @brief Validates GarageConfig naming every missing key without ever printing secret_access_key.
/// @param config Configuration to verify.
/// @return Success or invalid_argument error.
[[nodiscard]] auto validate_garage_config(const GarageConfig& config) -> Result<void>;

/// @brief Computes lowercase hexadecimal SHA-256 digest using libsodium.
/// @param bytes Input byte span.
/// @return 64-character lowercase hex digest.
[[nodiscard]] auto sha256_hex(std::span<const std::uint8_t> bytes) -> std::string;

/// @brief String overload of sha256_hex().
/// @param bytes Input bytes.
/// @return 64-character lowercase hex digest.
[[nodiscard]] auto sha256_hex(std::string_view bytes) -> std::string;

/// @brief Checks whether a string is exactly 64 lowercase hexadecimal digits.
/// @param digest Candidate digest text.
/// @return True when syntactically valid.
[[nodiscard]] auto is_valid_sha256_hex(std::string_view digest) noexcept -> bool;

/// @brief Verifies SHA-256 digest of bytes using constant-time comparison.
/// @param bytes Input bytes.
/// @param expected_digest Expected 64-character lowercase hex digest.
/// @return True when valid and equal.
[[nodiscard]] auto verify_digest(std::span<const std::uint8_t> bytes,
                                 std::string_view expected_digest) noexcept -> bool;

/// @brief String overload of verify_digest().
/// @param bytes Input bytes.
/// @param expected_digest Expected 64-character lowercase hex digest.
/// @return True when valid and equal.
[[nodiscard]] auto verify_digest(std::string_view bytes,
                                 std::string_view expected_digest) noexcept -> bool;

/// @brief Formats a content-addressed key as "sha256/<ab>/<cd>/<digest>".
/// @param digest Valid 64-character lowercase hex SHA-256 digest.
/// @return Object key or invalid_argument error.
[[nodiscard]] auto format_content_addressed_key(std::string_view digest) -> Result<std::string>;

/// @brief Rejects path traversal, absolute paths, null bytes, symlinks, and uncompressed size bombs.
/// @param entry Archive member metadata to validate.
/// @param cumulative_bytes Running uncompressed byte total, updated only when entry is valid.
/// @param max_total_bytes Maximum permitted cumulative uncompressed size.
/// @return Success or invalid_argument error.
[[nodiscard]] auto validate_archive_entry(const ArchiveEntry& entry,
                                          std::uint64_t& cumulative_bytes,
                                          std::uint64_t max_total_bytes = DEFAULT_MAX_ARCHIVE_BYTES)
    -> Result<void>;

}  // namespace cms::store
