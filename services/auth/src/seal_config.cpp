#include <cms/auth/seal_config.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_KEY_FILE_BYTES = 4096;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto trim_ws(std::string_view text) -> std::string_view {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

auto hex_nibble(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<std::uint8_t>(ch - 'a' + 10);
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<std::uint8_t>(ch - 'A' + 10);
  }
  return std::nullopt;
}

auto decode_hex(std::string_view text) -> std::optional<std::array<std::uint8_t, SEAL_KEY_BYTES>> {
  if (text.size() != SEAL_KEY_BYTES * 2) {
    return std::nullopt;
  }
  std::array<std::uint8_t, SEAL_KEY_BYTES> out{};
  for (std::size_t i = 0; i < SEAL_KEY_BYTES; ++i) {
    const auto hi = hex_nibble(text[i * 2]);
    const auto lo = hex_nibble(text[i * 2 + 1]);
    if (!hi || !lo) {
      return std::nullopt;
    }
    out[i] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(*hi) << 4U) |
                                       static_cast<std::uint32_t>(*lo));
  }
  return out;
}

auto b64_value(char ch) noexcept -> std::optional<std::uint8_t> {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<std::uint8_t>(ch - 'A');
  }
  if (ch >= 'a' && ch <= 'z') {
    return static_cast<std::uint8_t>(ch - 'a' + 26);
  }
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0' + 52);
  }
  if (ch == '+' || ch == '-') {
    return std::uint8_t{62};
  }
  if (ch == '/' || ch == '_') {
    return std::uint8_t{63};
  }
  return std::nullopt;
}

auto decode_base64(std::string_view text) -> std::optional<std::vector<std::uint8_t>> {
  while (!text.empty() && text.back() == '=') {
    text.remove_suffix(1);
  }
  if (text.empty() || text.size() % 4 == 1 || text.size() > 128) {
    return std::nullopt;
  }
  std::vector<std::uint8_t> out;
  std::size_t pos = 0;
  while (pos + 4 <= text.size()) {
    std::array<std::uint32_t, 4> d{};
    for (std::size_t i = 0; i < 4; ++i) {
      const auto decoded = b64_value(text[pos + i]);
      if (!decoded) {
        return std::nullopt;
      }
      d[i] = *decoded;
    }
    const std::uint32_t v = (d[0] << 18U) | (d[1] << 12U) | (d[2] << 6U) | d[3];
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    pos += 4;
  }
  const std::size_t tail = text.size() - pos;
  if (tail == 2) {
    const auto a = b64_value(text[pos]);
    const auto b = b64_value(text[pos + 1]);
    if (!a || !b || (static_cast<std::uint32_t>(*b) & 0x0FU) != 0U) {
      return std::nullopt;
    }
    out.push_back(static_cast<std::uint8_t>((static_cast<std::uint32_t>(*a) << 2U) |
                                            (static_cast<std::uint32_t>(*b) >> 4U)));
  } else if (tail == 3) {
    const auto a = b64_value(text[pos]);
    const auto b = b64_value(text[pos + 1]);
    const auto c = b64_value(text[pos + 2]);
    if (!a || !b || !c || (static_cast<std::uint32_t>(*c) & 0x03U) != 0U) {
      return std::nullopt;
    }
    const std::uint32_t av = *a;
    const std::uint32_t bv = *b;
    const std::uint32_t cv = *c;
    out.push_back(static_cast<std::uint8_t>((av << 2U) | (bv >> 4U)));
    out.push_back(static_cast<std::uint8_t>(((bv & 0x0FU) << 4U) | (cv >> 2U)));
  }
  return out;
}

auto read_key_file(std::string_view path, std::string_view env_name)
    -> Result<std::vector<std::uint8_t>> {
  std::ifstream in(std::string(path), std::ios::binary);
  if (!in) {
    return std::unexpected(
        invalid(std::string(env_name) + " names a master key file that cannot be opened"));
  }
  std::vector<char> buffer((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad() || buffer.empty() || buffer.size() > MAX_KEY_FILE_BYTES) {
    return std::unexpected(
        invalid(std::string(env_name) + " master key file is empty, unreadable, or too large"));
  }
  return std::vector<std::uint8_t>(buffer.begin(), buffer.end());
}

auto read_env_path(const SealEnvLookup& lookup, std::string_view env_name)
    -> std::optional<std::string> {
  const std::string name{env_name};
  if (lookup) {
    auto value = lookup(env_name);
    return (value && !value->empty()) ? value : std::nullopt;
  }
  const char* raw = std::getenv(name.c_str());
  if (raw == nullptr || raw[0] == '\0') {
    return std::nullopt;
  }
  return std::string(raw);
}

}  // namespace

auto decode_master_key_material(std::span<const std::uint8_t> file_bytes,
                                std::string_view env_name)
    -> Result<std::array<std::uint8_t, SEAL_KEY_BYTES>> {
  if (file_bytes.size() == SEAL_KEY_BYTES) {
    std::array<std::uint8_t, SEAL_KEY_BYTES> out{};
    std::copy(file_bytes.begin(), file_bytes.end(), out.begin());
    return out;
  }
  const std::string_view text(reinterpret_cast<const char*>(file_bytes.data()), file_bytes.size());
  const std::string_view trimmed = trim_ws(text);
  if (auto hex = decode_hex(trimmed); hex.has_value()) {
    return *hex;
  }
  auto b64 = decode_base64(trimmed);
  if (b64 && b64->size() == SEAL_KEY_BYTES) {
    std::array<std::uint8_t, SEAL_KEY_BYTES> out{};
    std::copy(b64->begin(), b64->end(), out.begin());
    return out;
  }
  return std::unexpected(invalid(std::string(env_name) +
                                 " file must contain 32 raw bytes, 64 hex chars, or base64 of 32 bytes"));
}

auto load_master_key(std::string_view path, std::string_view key_id, std::string_view env_name)
    -> Result<crypto::MasterKey> {
  if (key_id.empty()) {
    return std::unexpected(invalid(std::string(env_name) + "_ID must be configured"));
  }
  auto bytes = read_key_file(path, env_name);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  auto decoded = decode_master_key_material(*bytes, env_name);
  if (!decoded) {
    return std::unexpected(decoded.error());
  }
  auto key = crypto::MasterKey::from_bytes(key_id, *decoded);
  std::fill(decoded->begin(), decoded->end(), std::uint8_t{0});
  if (!key) {
    return std::unexpected(invalid(std::string(env_name) + "_ID is not a valid master key id"));
  }
  return *key;
}

auto build_sealer_from_runtime(const cms::rpc::RuntimeConfig& runtime, const SealEnvLookup& lookup)
    -> Result<crypto::EnvelopeSealer> {
  auto primary_file = read_env_path(lookup, SEAL_MASTER_KEY_ENV);
  if (!primary_file) {
    return std::unexpected(invalid(std::string(SEAL_MASTER_KEY_ENV) + " is required"));
  }
  if (runtime.seal_master_key_id.empty()) {
    return std::unexpected(invalid("CMS_SEAL_MASTER_KEY_ID is required"));
  }
  auto primary = load_master_key(*primary_file, runtime.seal_master_key_id, SEAL_MASTER_KEY_ENV);
  if (!primary) {
    return std::unexpected(primary.error());
  }
  auto previous_file = read_env_path(lookup, SEAL_MASTER_KEY_PREVIOUS_ENV);
  const bool has_prev_file = previous_file.has_value();
  const bool has_prev_id = !runtime.seal_master_key_previous_id.empty();
  if (has_prev_file != has_prev_id) {
    return std::unexpected(invalid(std::string(SEAL_MASTER_KEY_PREVIOUS_ENV) +
                                   " and CMS_SEAL_MASTER_KEY_PREVIOUS_ID must be set together"));
  }
  if (!has_prev_file) {
    auto ring = crypto::MasterKeyRing::create(std::move(*primary));
    if (!ring) {
      return std::unexpected(ring.error());
    }
    return crypto::EnvelopeSealer(std::move(*ring));
  }
  auto previous = load_master_key(*previous_file,
                                  runtime.seal_master_key_previous_id,
                                  SEAL_MASTER_KEY_PREVIOUS_ENV);
  if (!previous) {
    return std::unexpected(previous.error());
  }
  auto ring = crypto::MasterKeyRing::create(std::move(*primary), std::move(*previous));
  if (!ring) {
    return std::unexpected(ring.error());
  }
  return crypto::EnvelopeSealer(std::move(*ring));
}

}  // namespace cms::auth
