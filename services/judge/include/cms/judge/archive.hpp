#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::judge::nsjail {

inline constexpr std::size_t MAX_ARCHIVE_ENTRIES = 20'000;
inline constexpr std::size_t MAX_ARCHIVE_PATH_BYTES = 512;
inline constexpr std::int64_t MAX_ARCHIVE_BUNDLE_BYTES = 512LL * 1024 * 1024;

/// @brief Kind of a validated archive entry.
enum class ArchiveEntryType : std::uint8_t { file, directory };

/// @brief One validated archive entry with its bytes copied out of the archive.
struct ArchiveEntry {
  std::string path;
  ArchiveEntryType type{ArchiveEntryType::file};
  std::vector<std::byte> data;
};

/// @brief A fully validated archive ready for extraction.
struct ParsedArchive {
  std::string format;
  std::vector<ArchiveEntry> entries;
  std::size_t total_bytes{0};
};

/// @brief Validates an archive member path against traversal, absolute, and control-character attacks.
/// @param path Member path (a trailing slash for directories is ignored).
/// @return True when the path is a safe relative POSIX path with no `.` or `..` component.
[[nodiscard]] auto is_safe_archive_path(std::string_view path) -> bool;

/// @brief Parses and validates a tar (ustar) or zip archive without extracting it.
///
/// Rejects path traversal (`..`, absolute, backslash), symlink and hardlink tar entries, zip entries
/// with Unix symlink/special mode bits, non-stored zip compression, truncated headers, duplicate
/// members, more than `MAX_ARCHIVE_ENTRIES` entries, and any total size above @p declared_bundle_bytes.
/// @param bytes Archive bytes.
/// @param declared_bundle_bytes Declared uncompressed bundle size cap.
/// @return Parsed archive or `invalid_argument` naming the defect.
[[nodiscard]] auto parse_archive(std::span<const std::byte> bytes,
                                 std::size_t declared_bundle_bytes) -> Result<ParsedArchive>;

/// @brief Extracts a validated archive under @p destination without following symlinks.
/// @param archive Validated archive.
/// @param destination Fresh destination directory.
/// @return Success or an I/O error naming the member.
[[nodiscard]] auto extract_archive(const ParsedArchive& archive,
                                   const std::filesystem::path& destination) -> Result<void>;

/// @brief Parses and extracts an archive in one step.
/// @param bytes Archive bytes.
/// @param declared_bundle_bytes Declared uncompressed bundle size cap.
/// @param destination Fresh destination directory.
/// @return Parsed archive or an error.
[[nodiscard]] auto extract_bundle(std::span<const std::byte> bytes,
                                  std::size_t declared_bundle_bytes,
                                  const std::filesystem::path& destination)
    -> Result<ParsedArchive>;

}  // namespace cms::judge::nsjail
