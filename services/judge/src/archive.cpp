#include <cms/judge/archive.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <unistd.h>

namespace cms::judge::nsjail {
namespace {

constexpr std::size_t TAR_BLOCK_BYTES = 512;
constexpr std::size_t TAR_NAME_OFFSET = 0;
constexpr std::size_t TAR_NAME_BYTES = 100;
constexpr std::size_t TAR_SIZE_OFFSET = 124;
constexpr std::size_t TAR_SIZE_BYTES = 12;
constexpr std::size_t TAR_CHECKSUM_OFFSET = 148;
constexpr std::size_t TAR_CHECKSUM_BYTES = 8;
constexpr std::size_t TAR_TYPE_OFFSET = 156;
constexpr std::size_t TAR_MAGIC_OFFSET = 257;
constexpr std::size_t TAR_PREFIX_OFFSET = 345;
constexpr std::size_t TAR_PREFIX_BYTES = 155;
constexpr std::size_t ZIP_EOCD_MIN_BYTES = 22;
constexpr std::size_t ZIP_MAX_COMMENT_BYTES = 65535;
constexpr std::size_t ZIP_CENTRAL_HEADER_BYTES = 46;
constexpr std::size_t ZIP_LOCAL_HEADER_BYTES = 30;

auto read_u16(std::span<const std::byte> bytes, std::size_t offset) -> std::uint32_t {
  return static_cast<std::uint32_t>(std::to_integer<unsigned char>(bytes[offset])) |
         (static_cast<std::uint32_t>(std::to_integer<unsigned char>(bytes[offset + 1])) << 8U);
}

auto read_u32(std::span<const std::byte> bytes, std::size_t offset) -> std::uint32_t {
  return read_u16(bytes, offset) | (read_u16(bytes, offset + 2) << 16U);
}

auto text_of(std::span<const std::byte> bytes) -> std::string {
  if (bytes.empty()) {
    return {};
  }
  return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

auto strip_trailing_slashes(std::string_view path) noexcept -> std::string_view {
  while (!path.empty() && path.back() == '/') {
    path.remove_suffix(1);
  }
  return path;
}

auto parse_octal(std::span<const std::byte> field) -> Result<std::uint64_t> {
  auto value = std::uint64_t{0};
  auto saw_digit = false;
  for (const auto byte : field) {
    const auto ch = static_cast<unsigned char>(std::to_integer<unsigned char>(byte));
    if (ch == ' ' || ch == '\0') {
      if (saw_digit) {
        break;
      }
      continue;
    }
    if (ch < '0' || ch > '7') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "archive has a non-octal header field"));
    }
    saw_digit = true;
    if (value > (UINT64_MAX >> 3U)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "archive octal field overflows"));
    }
    value = (value << 3U) | static_cast<std::uint64_t>(ch - '0');
  }
  if (!saw_digit) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "archive has an empty octal field"));
  }
  return value;
}

auto all_zero(std::span<const std::byte> bytes) noexcept -> bool {
  for (const auto byte : bytes) {
    if (byte != std::byte{0}) {
      return false;
    }
  }
  return true;
}

auto tar_checksum_valid(std::span<const std::byte> header) -> Result<void> {
  auto expected = parse_octal(header.subspan(TAR_CHECKSUM_OFFSET, TAR_CHECKSUM_BYTES));
  if (!expected.has_value()) {
    return std::unexpected(expected.error());
  }
  auto sum = std::uint64_t{0};
  for (std::size_t index = 0; index < header.size(); ++index) {
    const auto in_checksum = index >= TAR_CHECKSUM_OFFSET &&
                             index < TAR_CHECKSUM_OFFSET + TAR_CHECKSUM_BYTES;
    sum += in_checksum ? 0x20U
                       : static_cast<std::uint64_t>(std::to_integer<unsigned char>(header[index]));
  }
  if (sum != *expected) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "tar header checksum mismatch"));
  }
  return {};
}

auto parse_tar(std::span<const std::byte> bytes, std::size_t declared_bundle_bytes)
    -> Result<ParsedArchive> {
  auto archive = ParsedArchive{.format = "tar", .entries = {}, .total_bytes = 0};
  auto seen = std::map<std::string, bool>{};
  std::size_t position = 0;
  while (position < bytes.size()) {
    if (bytes.size() - position < TAR_BLOCK_BYTES) {
      if (all_zero(bytes.subspan(position))) {
        break;
      }
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated tar header block"));
    }
    const auto header = bytes.subspan(position, TAR_BLOCK_BYTES);
    if (all_zero(header)) {
      if (!all_zero(bytes.subspan(position + TAR_BLOCK_BYTES))) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "non-zero data after tar end-of-archive block"));
      }
      break;
    }
    auto checksum = tar_checksum_valid(header);
    if (!checksum.has_value()) {
      return std::unexpected(checksum.error());
    }
    const auto magic = text_of(header.subspan(TAR_MAGIC_OFFSET, 5));
    if (magic != "ustar") {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "tar archive is not in ustar format"));
    }
    auto name = text_of(header.subspan(TAR_NAME_OFFSET, TAR_NAME_BYTES));
    const auto nul = name.find('\0');
    if (nul != std::string::npos) {
      name.resize(nul);
    }
    auto prefix = text_of(header.subspan(TAR_PREFIX_OFFSET, TAR_PREFIX_BYTES));
    const auto prefix_nul = prefix.find('\0');
    if (prefix_nul != std::string::npos) {
      prefix.resize(prefix_nul);
    }
    auto full_path = prefix;
    if (!full_path.empty()) {
      full_path.push_back('/');
    }
    full_path += name;
    const auto type_flag = static_cast<char>(std::to_integer<unsigned char>(header[TAR_TYPE_OFFSET]));
    auto type = ArchiveEntryType::file;
    if (type_flag == '0' || type_flag == '\0') {
      type = ArchiveEntryType::file;
    } else if (type_flag == '5') {
      type = ArchiveEntryType::directory;
    } else if (type_flag == '1') {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "tar archive contains a hardlink entry"));
    } else if (type_flag == '2') {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "tar archive contains a symlink entry"));
    } else {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "tar archive contains an unsupported entry type"));
    }
    auto size_field = parse_octal(header.subspan(TAR_SIZE_OFFSET, TAR_SIZE_BYTES));
    if (!size_field.has_value()) {
      return std::unexpected(size_field.error());
    }
    const auto entry_size = static_cast<std::size_t>(*size_field);
    if (type == ArchiveEntryType::directory && entry_size != 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "tar directory entry declares non-zero size"));
    }
    if (entry_size > declared_bundle_bytes - archive.total_bytes) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "tar archive exceeds the declared bundle size (decompression bomb)"));
    }
    const auto normalized = strip_trailing_slashes(full_path);
    if (!is_safe_archive_path(full_path)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "archive member path is unsafe: " + full_path));
    }
    if (type == ArchiveEntryType::file && !full_path.empty() && full_path.back() == '/') {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "tar file entry has a directory path"));
    }
    if (!seen.emplace(std::string{normalized}, true).second) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "archive contains a duplicate member: " +
                                                       std::string{normalized}));
    }
    if (archive.entries.size() >= MAX_ARCHIVE_ENTRIES) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "archive exceeds the member count limit"));
    }
    position += TAR_BLOCK_BYTES;
    if (entry_size > bytes.size() - position) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated tar member data"));
    }
    auto data = std::vector<std::byte>{};
    if (entry_size > 0) {
      data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(position),
                  bytes.begin() + static_cast<std::ptrdiff_t>(position + entry_size));
    }
    const auto padded = ((entry_size + TAR_BLOCK_BYTES - 1) / TAR_BLOCK_BYTES) * TAR_BLOCK_BYTES;
    if (padded > bytes.size() - position) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated tar member padding"));
    }
    position += padded;
    archive.total_bytes += entry_size;
    archive.entries.push_back(
        ArchiveEntry{.path = std::string{normalized}, .type = type, .data = std::move(data)});
  }
  return archive;
}

auto zip_format_ok(std::span<const std::byte> bytes) noexcept -> bool {
  if (bytes.size() < 4) {
    return false;
  }
  const auto signature = read_u32(bytes, 0);
  return signature == 0x04034b50U || signature == 0x06054b50U || signature == 0x02014b50U;
}

auto parse_zip(std::span<const std::byte> bytes, std::size_t declared_bundle_bytes)
    -> Result<ParsedArchive> {
  if (bytes.size() < ZIP_EOCD_MIN_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip archive is truncated"));
  }
  const auto search_start =
      bytes.size() > ZIP_EOCD_MIN_BYTES + ZIP_MAX_COMMENT_BYTES
          ? bytes.size() - (ZIP_EOCD_MIN_BYTES + ZIP_MAX_COMMENT_BYTES)
          : std::size_t{0};
  auto eocd = std::optional<std::size_t>{};
  for (auto position = bytes.size() - ZIP_EOCD_MIN_BYTES;; --position) {
    if (position < bytes.size() && read_u32(bytes, position) == 0x06054b50U) {
      const auto comment_length = read_u16(bytes, position + 20);
      if (position + ZIP_EOCD_MIN_BYTES + comment_length == bytes.size()) {
        eocd = position;
        break;
      }
    }
    if (position == search_start) {
      break;
    }
  }
  if (!eocd.has_value()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip end-of-central-directory record not found"));
  }
  const auto total_entries = read_u16(bytes, *eocd + 10);
  const auto central_size = read_u32(bytes, *eocd + 12);
  const auto central_offset = read_u32(bytes, *eocd + 16);
  if (total_entries > MAX_ARCHIVE_ENTRIES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "zip archive exceeds the member count limit"));
  }
  if (central_offset > *eocd || central_size > *eocd - central_offset) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip central directory is out of bounds"));
  }
  auto archive = ParsedArchive{.format = "zip", .entries = {}, .total_bytes = 0};
  auto seen = std::map<std::string, bool>{};
  auto position = static_cast<std::size_t>(central_offset);
  const auto central_end = position + static_cast<std::size_t>(central_size);
  for (std::uint32_t index = 0; index < total_entries; ++index) {
    if (position + ZIP_CENTRAL_HEADER_BYTES > central_end ||
        read_u32(bytes, position) != 0x02014b50U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip central directory entry is malformed"));
    }
    const auto made_by = read_u16(bytes, position + 4);
    (void)made_by;
    const auto flags = read_u16(bytes, position + 8);
    const auto method = read_u16(bytes, position + 10);
    const auto compressed_size = read_u32(bytes, position + 20);
    const auto uncompressed_size = read_u32(bytes, position + 24);
    const auto name_length = read_u16(bytes, position + 28);
    const auto extra_length = read_u16(bytes, position + 30);
    const auto comment_length = read_u16(bytes, position + 32);
    const auto external_attributes = read_u32(bytes, position + 38);
    const auto local_offset = read_u32(bytes, position + 42);
    const auto next = position + ZIP_CENTRAL_HEADER_BYTES + name_length + extra_length + comment_length;
    if (next > central_end) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip central directory entry overruns its record"));
    }
    if ((flags & 0x0001U) != 0U || (flags & 0x0040U) != 0U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip archive contains an encrypted entry"));
    }
    if (method != 0U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip archive uses unsupported compression; stored entries only"));
    }
    if (compressed_size != uncompressed_size) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip stored entry size mismatch"));
    }
    const auto name_bytes = bytes.subspan(position + ZIP_CENTRAL_HEADER_BYTES, name_length);
    const auto name = text_of(name_bytes);
    const auto unix_mode = (external_attributes >> 16U) & 0xF000U;
    if (unix_mode == 0xA000U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip archive contains a symlink entry"));
    }
    if (unix_mode != 0x0000U && unix_mode != 0x4000U && unix_mode != 0x8000U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip archive contains a special-file entry"));
    }
    auto is_directory = unix_mode == 0x4000U || (!name.empty() && name.back() == '/');
    if (is_directory && uncompressed_size != 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "zip directory entry declares non-zero size"));
    }
    if (uncompressed_size > declared_bundle_bytes - archive.total_bytes) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "zip archive exceeds the declared bundle size (decompression bomb)"));
    }
    const auto normalized = strip_trailing_slashes(name);
    if (!is_safe_archive_path(name)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "archive member path is unsafe: " + name));
    }
    if (!seen.emplace(std::string{normalized}, true).second) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "archive contains a duplicate member: " +
                                                       std::string{normalized}));
    }
    if (local_offset > bytes.size() || bytes.size() - local_offset < ZIP_LOCAL_HEADER_BYTES ||
        read_u32(bytes, local_offset) != 0x04034b50U) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip local header is malformed"));
    }
    const auto local_name_length = read_u16(bytes, local_offset + 26);
    const auto local_extra_length = read_u16(bytes, local_offset + 28);
    if (local_name_length != name_length) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip local and central names disagree"));
    }
    const auto local_name_offset = static_cast<std::size_t>(local_offset) + ZIP_LOCAL_HEADER_BYTES;
    if (local_name_offset + local_name_length + local_extra_length > bytes.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip local header is truncated"));
    }
    if (text_of(bytes.subspan(local_name_offset, local_name_length)) != name) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip local and central names disagree"));
    }
    const auto data_offset = local_name_offset + local_name_length + local_extra_length;
    if (uncompressed_size > bytes.size() - data_offset) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "zip member data is truncated"));
    }
    auto data = std::vector<std::byte>{};
    data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(data_offset),
                bytes.begin() + static_cast<std::ptrdiff_t>(data_offset + uncompressed_size));
    archive.total_bytes += uncompressed_size;
    archive.entries.push_back(ArchiveEntry{
        .path = std::string{normalized},
        .type = is_directory ? ArchiveEntryType::directory : ArchiveEntryType::file,
        .data = std::move(data),
    });
    position = next;
  }
  return archive;
}

}  // namespace

auto is_safe_archive_path(std::string_view path) -> bool {
  if (path.empty() || path.size() > MAX_ARCHIVE_PATH_BYTES || path.front() == '/') {
    return false;
  }
  for (const char ch : path) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || ch == '\\' || ch == ':' || ch == '\0') {
      return false;
    }
  }
  const auto trimmed = strip_trailing_slashes(path);
  if (trimmed.empty()) {
    return false;
  }
  std::size_t start = 0;
  while (start <= trimmed.size()) {
    const auto separator = trimmed.find('/', start);
    const auto end = separator == std::string_view::npos ? trimmed.size() : separator;
    const auto component = trimmed.substr(start, end - start);
    if (component.empty() || component == "." || component == ".." || component.size() > 255) {
      return false;
    }
    if (separator == std::string_view::npos) {
      break;
    }
    start = separator + 1;
  }
  return true;
}

auto parse_archive(std::span<const std::byte> bytes, std::size_t declared_bundle_bytes)
    -> Result<ParsedArchive> {
  if (declared_bundle_bytes == 0 ||
      declared_bundle_bytes > static_cast<std::size_t>(MAX_ARCHIVE_BUNDLE_BYTES)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "declared bundle size is out of range"));
  }
  if (bytes.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "archive is empty"));
  }
  if (zip_format_ok(bytes)) {
    return parse_zip(bytes, declared_bundle_bytes);
  }
  return parse_tar(bytes, declared_bundle_bytes);
}

auto extract_archive(const ParsedArchive& archive, const std::filesystem::path& destination)
    -> Result<void> {
  if (destination.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "destination is empty"));
  }
  auto error = std::error_code{};
  std::filesystem::create_directories(destination.parent_path(), error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot create archive parent: " + error.message()));
  }
  if (std::filesystem::exists(destination, error)) {
    return std::unexpected(
        Error::make(ErrorCode::conflict, "archive destination already exists"));
  }
  error.clear();
  static std::atomic<std::uint64_t> counter{0};
  const auto temporary = destination.parent_path() /
                         (destination.filename().string() +
                          ".tmp-" + std::to_string(static_cast<long>(::getpid())) + "-" +
                          std::to_string(counter.fetch_add(1)));
  if (!std::filesystem::create_directory(temporary, error)) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot create temporary extraction directory: " +
                                           error.message()));
  }
  const auto cleanup = [&temporary]() {
    auto cleanup_error = std::error_code{};
    std::filesystem::remove_all(temporary, cleanup_error);
  };
  constexpr auto DIRECTORY_PERMISSIONS =
      std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
      std::filesystem::perms::group_exec;
  constexpr auto FILE_PERMISSIONS = std::filesystem::perms::owner_read |
                                    std::filesystem::perms::owner_write |
                                    std::filesystem::perms::group_read;
  std::filesystem::permissions(temporary, DIRECTORY_PERMISSIONS,
                               std::filesystem::perm_options::replace, error);
  if (error) {
    cleanup();
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot set extraction directory mode: " + error.message()));
  }
  for (const auto& entry : archive.entries) {
    if (!is_safe_archive_path(entry.path)) {
      cleanup();
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "archive member path is unsafe: " + entry.path));
    }
    const auto target = (temporary / std::filesystem::path{entry.path}).lexically_normal();
    const auto temporary_text = temporary.string();
    const auto target_text = target.string();
    if (target_text.size() <= temporary_text.size() ||
        target_text.compare(0, temporary_text.size(), temporary_text) != 0 ||
        target_text[temporary_text.size()] != '/') {
      cleanup();
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "archive member escapes destination"));
    }
    if (entry.type == ArchiveEntryType::directory) {
      std::filesystem::create_directories(target, error);
      if (error) {
        cleanup();
        return std::unexpected(Error::make(ErrorCode::internal,
                                           "cannot create directory " + entry.path + ": " +
                                               error.message()));
      }
      std::filesystem::permissions(target, DIRECTORY_PERMISSIONS,
                                   std::filesystem::perm_options::replace, error);
      if (error) {
        cleanup();
        return std::unexpected(Error::make(ErrorCode::internal,
                                           "cannot set directory mode for " + entry.path + ": " +
                                               error.message()));
      }
      continue;
    }
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) {
      cleanup();
      return std::unexpected(Error::make(ErrorCode::internal,
                                         "cannot create parent directory for " + entry.path + ": " +
                                             error.message()));
    }
    std::filesystem::permissions(target.parent_path(), DIRECTORY_PERMISSIONS,
                                 std::filesystem::perm_options::replace, error);
    if (error) {
      cleanup();
      return std::unexpected(Error::make(ErrorCode::internal,
                                         "cannot set parent directory mode for " + entry.path +
                                             ": " + error.message()));
    }
    if (std::filesystem::exists(target, error)) {
      cleanup();
      return std::unexpected(
          Error::make(ErrorCode::conflict, "archive member already exists: " + entry.path));
    }
    error.clear();
    auto stream = std::ofstream{target, std::ios::binary | std::ios::trunc};
    if (!stream) {
      cleanup();
      return std::unexpected(
          Error::make(ErrorCode::internal, "cannot create file " + entry.path));
    }
    if (!entry.data.empty()) {
      stream.write(reinterpret_cast<const char*>(entry.data.data()),
                   static_cast<std::streamsize>(entry.data.size()));
    }
    stream.flush();
    if (!stream) {
      cleanup();
      return std::unexpected(
          Error::make(ErrorCode::internal, "cannot write file " + entry.path));
    }
    stream.close();
    std::filesystem::permissions(target, FILE_PERMISSIONS,
                                 std::filesystem::perm_options::replace, error);
    if (error) {
      cleanup();
      return std::unexpected(Error::make(ErrorCode::internal,
                                         "cannot set file mode for " + entry.path + ": " +
                                             error.message()));
    }
  }
  std::filesystem::rename(temporary, destination, error);
  if (error) {
    cleanup();
    return std::unexpected(Error::make(ErrorCode::conflict,
                                       "cannot finalize extraction directory: " + error.message()));
  }
  return {};
}

auto extract_bundle(std::span<const std::byte> bytes, std::size_t declared_bundle_bytes,
                    const std::filesystem::path& destination) -> Result<ParsedArchive> {
  auto archive = parse_archive(bytes, declared_bundle_bytes);
  if (!archive.has_value()) {
    return std::unexpected(archive.error());
  }
  auto extracted = extract_archive(*archive, destination);
  if (!extracted.has_value()) {
    return std::unexpected(extracted.error());
  }
  return archive;
}

}  // namespace cms::judge::nsjail
