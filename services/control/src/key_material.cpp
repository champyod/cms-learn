#include "key_material.hpp"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sodium.h>

namespace cms::control {
namespace {

constexpr std::size_t MAX_KEY_FILE_BYTES = 8192;

[[nodiscard]] auto read_key_file(std::string_view path, std::string_view env_var)
    -> Result<std::string> {
  if (path.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, std::string{env_var} + " is missing"));
  }
  std::ifstream file{std::string{path}, std::ios::binary};
  if (!file.is_open()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, std::string{env_var} + " file is not readable"));
  }
  file.seekg(0, std::ios::end);
  const auto size = file.tellg();
  if (size < 0 || static_cast<std::size_t>(size) > MAX_KEY_FILE_BYTES) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, std::string{env_var} + " file size is out of bounds"));
  }
  file.seekg(0, std::ios::beg);
  std::string contents(static_cast<std::size_t>(size), '\0');
  if (!contents.empty()) {
    file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!file) {
      return std::unexpected(Error::make(
          ErrorCode::invalid_argument, std::string{env_var} + " file read failed"));
    }
  }
  if (contents.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, std::string{env_var} + " file is empty"));
  }
  return contents;
}

[[nodiscard]] auto trim_whitespace(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

[[nodiscard]] auto hex_nibble(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<std::uint8_t>(10 + (ch - 'a'));
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<std::uint8_t>(10 + (ch - 'A'));
  }
  return std::nullopt;
}

[[nodiscard]] auto decode_hex(std::string_view text) -> std::optional<std::vector<std::uint8_t>> {
  if (text.empty() || (text.size() % 2U) != 0U) {
    return std::nullopt;
  }
  std::vector<std::uint8_t> out(text.size() / 2U);
  for (std::size_t i = 0; i < out.size(); ++i) {
    const auto hi = hex_nibble(text[i * 2U]);
    const auto lo = hex_nibble(text[(i * 2U) + 1U]);
    if (!hi || !lo) {
      return std::nullopt;
    }
    out[i] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(*hi) << 4U) |
                                       static_cast<std::uint32_t>(*lo));
  }
  return out;
}

[[nodiscard]] auto decode_base64(std::string_view text)
    -> std::optional<std::vector<std::uint8_t>> {
  if (text.empty()) {
    return std::nullopt;
  }
  std::vector<std::uint8_t> out((text.size() / 4U + 1U) * 3U + 3U);
  std::size_t decoded_len = 0;
  if (sodium_base642bin(out.data(), out.size(), text.data(), text.size(), nullptr, &decoded_len,
                        nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
    if (sodium_base642bin(out.data(), out.size(), text.data(), text.size(), nullptr, &decoded_len,
                          nullptr, sodium_base64_VARIANT_ORIGINAL_NO_PADDING) != 0) {
      return std::nullopt;
    }
  }
  out.resize(decoded_len);
  return out;
}

[[nodiscard]] auto invalid_key_error(std::string_view env_var) -> Error {
  return Error::make(
      ErrorCode::invalid_argument,
      std::string{env_var} + " must contain a key as raw bytes, hex, or base64 of the expected length");
}

[[nodiscard]] auto env_path(const cms::rpc::EnvLookup& lookup, std::string_view env_var)
    -> std::optional<std::string> {
  if (lookup) {
    auto value = lookup(env_var);
    return (value && !value->empty()) ? value : std::nullopt;
  }
  const std::string key{env_var};
  const char* raw = std::getenv(key.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::nullopt;
  }
  return std::string(raw);
}

}  // namespace

auto decode_master_key_material(std::string_view contents, std::string_view env_var)
    -> Result<std::array<std::uint8_t, cms::crypto::MASTER_KEY_BYTES>> {
  if (contents.size() == cms::crypto::MASTER_KEY_BYTES) {
    std::array<std::uint8_t, cms::crypto::MASTER_KEY_BYTES> key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
      key[i] = static_cast<std::uint8_t>(contents[i]);
    }
    return key;
  }
  const std::string_view trimmed = trim_whitespace(contents);
  std::optional<std::vector<std::uint8_t>> decoded;
  if (trimmed.size() == cms::crypto::MASTER_KEY_BYTES * 2U) {
    decoded = decode_hex(trimmed);
  }
  if (!decoded.has_value()) {
    decoded = decode_base64(trimmed);
  }
  if (!decoded.has_value() || decoded->size() != cms::crypto::MASTER_KEY_BYTES) {
    return std::unexpected(invalid_key_error(env_var));
  }
  std::array<std::uint8_t, cms::crypto::MASTER_KEY_BYTES> key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = (*decoded)[i];
  }
  sodium_memzero(decoded->data(), decoded->size());
  return key;
}

auto decode_ed25519_key_material(std::string_view contents, std::string_view env_var)
    -> Result<cms::crypto::Ed25519Keypair> {
  std::optional<std::vector<std::uint8_t>> bytes;
  if (contents.size() == cms::crypto::ED25519_SEED_BYTES ||
      contents.size() == cms::crypto::ED25519_SECRET_KEY_BYTES) {
    std::vector<std::uint8_t> raw(contents.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
      raw[i] = static_cast<std::uint8_t>(contents[i]);
    }
    bytes = std::move(raw);
  } else {
    const std::string_view trimmed = trim_whitespace(contents);
    if (trimmed.size() == cms::crypto::ED25519_SEED_BYTES * 2U ||
        trimmed.size() == cms::crypto::ED25519_SECRET_KEY_BYTES * 2U) {
      bytes = decode_hex(trimmed);
    }
    if (!bytes.has_value()) {
      bytes = decode_base64(trimmed);
    }
  }
  if (!bytes.has_value()) {
    return std::unexpected(invalid_key_error(env_var));
  }
  Result<cms::crypto::Ed25519Keypair> keypair = std::unexpected(invalid_key_error(env_var));
  if (bytes->size() == cms::crypto::ED25519_SEED_BYTES) {
    keypair = cms::crypto::Ed25519Keypair::from_seed(
        std::span<const std::uint8_t>{bytes->data(), bytes->size()});
  } else if (bytes->size() == cms::crypto::ED25519_SECRET_KEY_BYTES) {
    keypair = cms::crypto::Ed25519Keypair::from_secret_key(
        std::span<const std::uint8_t>{bytes->data(), bytes->size()});
  }
  sodium_memzero(bytes->data(), bytes->size());
  return keypair;
}

auto load_master_key_ring(const cms::rpc::RuntimeConfig& runtime,
                          const cms::rpc::EnvLookup& lookup)
    -> Result<cms::crypto::MasterKeyRing> {
  auto primary_file = env_path(lookup, CONTROL_SEAL_MASTER_KEY_ENV);
  if (!primary_file) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, std::string{CONTROL_SEAL_MASTER_KEY_ENV} + " is missing"));
  }
  if (runtime.seal_master_key_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "CMS_SEAL_MASTER_KEY_ID is missing"));
  }
  auto primary_contents = read_key_file(*primary_file, CONTROL_SEAL_MASTER_KEY_ENV);
  if (!primary_contents.has_value()) {
    return std::unexpected(primary_contents.error());
  }
  auto primary_bytes = decode_master_key_material(*primary_contents, CONTROL_SEAL_MASTER_KEY_ENV);
  sodium_memzero(primary_contents->data(), primary_contents->size());
  if (!primary_bytes.has_value()) {
    return std::unexpected(primary_bytes.error());
  }
  auto primary = cms::crypto::MasterKey::from_bytes(runtime.seal_master_key_id, *primary_bytes);
  sodium_memzero(primary_bytes->data(), primary_bytes->size());
  if (!primary.has_value()) {
    return std::unexpected(primary.error());
  }

  auto previous_file = env_path(lookup, CONTROL_SEAL_MASTER_KEY_PREVIOUS_ENV);
  const bool has_previous_file = previous_file.has_value();
  const bool has_previous_id = !runtime.seal_master_key_previous_id.empty();
  if (!has_previous_file && !has_previous_id) {
    return cms::crypto::MasterKeyRing::create(std::move(*primary));
  }
  if (!has_previous_file) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       std::string{CONTROL_SEAL_MASTER_KEY_PREVIOUS_ENV} +
                                           " is missing"));
  }
  if (!has_previous_id) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "CMS_SEAL_MASTER_KEY_PREVIOUS_ID is missing"));
  }
  auto previous_contents =
      read_key_file(*previous_file, CONTROL_SEAL_MASTER_KEY_PREVIOUS_ENV);
  if (!previous_contents.has_value()) {
    return std::unexpected(previous_contents.error());
  }
  auto previous_bytes = decode_master_key_material(*previous_contents,
                                                   CONTROL_SEAL_MASTER_KEY_PREVIOUS_ENV);
  sodium_memzero(previous_contents->data(), previous_contents->size());
  if (!previous_bytes.has_value()) {
    return std::unexpected(previous_bytes.error());
  }
  auto previous = cms::crypto::MasterKey::from_bytes(runtime.seal_master_key_previous_id,
                                                     *previous_bytes);
  sodium_memzero(previous_bytes->data(), previous_bytes->size());
  if (!previous.has_value()) {
    return std::unexpected(previous.error());
  }
  return cms::crypto::MasterKeyRing::create(std::move(*primary), std::move(*previous));
}

auto load_checkpoint_signing_key(const cms::rpc::RuntimeConfig& runtime)
    -> Result<CheckpointSigningKey> {
  if (runtime.audit_checkpoint_signing_key_file.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE is missing"));
  }
  if (runtime.audit_checkpoint_signing_key_id.empty()) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_ID is missing"));
  }
  auto contents = read_key_file(runtime.audit_checkpoint_signing_key_file,
                                "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE");
  if (!contents.has_value()) {
    return std::unexpected(contents.error());
  }
  auto keypair = decode_ed25519_key_material(*contents, "CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE");
  sodium_memzero(contents->data(), contents->size());
  if (!keypair.has_value()) {
    return std::unexpected(keypair.error());
  }
  return CheckpointSigningKey{std::move(*keypair), runtime.audit_checkpoint_signing_key_id};
}

}  // namespace cms::control
