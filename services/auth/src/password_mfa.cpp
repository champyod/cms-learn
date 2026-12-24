#include <cms/auth/password_mfa.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/params.h>
#include <sodium.h>

namespace cms::auth {
namespace {

constexpr int BASE64_VARIANT = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
constexpr std::uint8_t WEBAUTHN_FLAG_UP = 0x01U;
constexpr std::uint8_t WEBAUTHN_FLAG_UV = 0x04U;
constexpr std::size_t MIN_AUTHENTICATOR_DATA_BYTES = 37;
constexpr std::size_t P256_COORD_BYTES = 32;
constexpr std::size_t ED25519_PUB_BYTES = 32;
constexpr std::size_t MAX_CLIENT_DATA_BYTES = 16384;
constexpr std::size_t MAX_COSE_KEY_BYTES = 4096;
constexpr std::size_t MAX_RECOVERY_CODES_BATCH = 32;
constexpr std::size_t RECOVERY_CODE_RANDOM_BYTES = 10;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

struct EvpMacCtxDeleter {
  void operator()(EVP_MAC_CTX* ptr) const noexcept { EVP_MAC_CTX_free(ptr); }
};

struct EvpPkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* ptr) const noexcept { EVP_PKEY_CTX_free(ptr); }
};

struct EvpPkeyDeleter {
  void operator()(EVP_PKEY* ptr) const noexcept { EVP_PKEY_free(ptr); }
};

struct EvpMdCtxDeleter {
  void operator()(EVP_MD_CTX* ptr) const noexcept { EVP_MD_CTX_free(ptr); }
};

struct OsslParamBldDeleter {
  void operator()(OSSL_PARAM_BLD* ptr) const noexcept { OSSL_PARAM_BLD_free(ptr); }
};

struct OsslParamDeleter {
  void operator()(OSSL_PARAM* ptr) const noexcept { OSSL_PARAM_free(ptr); }
};

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

template <typename T>
auto as_bytes(std::span<const T> input) -> std::span<const std::byte> {
  return std::as_bytes(input);
}

auto sha256_string(std::string_view text) -> std::array<std::uint8_t, 32> {
  std::array<std::uint8_t, 32> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  return digest;
}

auto is_b64url_char(char ch) noexcept -> bool {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
         ch == '-' || ch == '_';
}

auto encode_b64url(std::span<const std::uint8_t> raw) -> std::optional<std::string> {
  const auto max_len = sodium_base64_encoded_len(raw.size(), BASE64_VARIANT);
  std::string out(max_len, '\0');
  const auto* written =
      sodium_bin2base64(out.data(), out.size(), raw.empty() ? nullptr : raw.data(), raw.size(),
                        BASE64_VARIANT);
  if (written == nullptr) {
    return std::nullopt;
  }
  out.resize(std::string_view{written}.size());
  return out;
}

auto decode_b64url(std::string_view encoded) -> std::optional<std::vector<std::uint8_t>> {
  if (encoded.empty() || encoded.size() % 4 == 1) {
    return std::nullopt;
  }
  for (const char ch : encoded) {
    if (!is_b64url_char(ch)) {
      return std::nullopt;
    }
  }
  std::vector<std::uint8_t> decoded(encoded.size());
  std::size_t actual_len = 0;
  const char* b64_end = nullptr;
  if (sodium_base642bin(decoded.data(), decoded.size(), encoded.data(), encoded.size(), nullptr,
                        &actual_len, &b64_end, BASE64_VARIANT) != 0) {
    return std::nullopt;
  }
  if (b64_end != encoded.data() + encoded.size()) {
    return std::nullopt;
  }
  decoded.resize(actual_len);
  const auto reencoded = encode_b64url(decoded);
  if (!reencoded || *reencoded != encoded) {
    return std::nullopt;
  }
  return decoded;
}

auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(),
                     [](unsigned char ch) { return std::isspace(ch) != 0; });
}

auto count_utf8_codepoints(std::string_view text) -> std::optional<std::size_t> {
  std::size_t count = 0;
  std::size_t idx = 0;
  while (idx < text.size()) {
    const auto byte = static_cast<unsigned char>(text[idx]);
    std::size_t width = 0;
    if ((byte & 0x80U) == 0U) {
      width = 1;
    } else if ((byte & 0xE0U) == 0xC0U) {
      width = 2;
    } else if ((byte & 0xF0U) == 0xE0U) {
      width = 3;
    } else if ((byte & 0xF8U) == 0xF0U) {
      width = 4;
    } else {
      return std::nullopt;
    }
    if (idx + width > text.size()) {
      return std::nullopt;
    }
    for (std::size_t j = 1; j < width; ++j) {
      if ((static_cast<unsigned char>(text[idx + j]) & 0xC0U) != 0x80U) {
        return std::nullopt;
      }
    }
    idx += width;
    ++count;
  }
  return count;
}

auto is_valid_uuid_text(std::string_view text) noexcept -> bool {
  if (text.size() != 36) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char ch = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') {
        return false;
      }
    } else {
      const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                       (ch >= 'A' && ch <= 'F');
      if (!hex) {
        return false;
      }
    }
  }
  return true;
}

auto generate_uuid_v7() -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, 16> raw{};
  randombytes_buf(raw.data(), raw.size());
  std::int64_t ms = 0;
  struct timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    ms = static_cast<std::int64_t>(ts.tv_sec) * 1000LL +
         static_cast<std::int64_t>(ts.tv_nsec / 1000000L);
  }
  const auto u_ms = static_cast<std::uint64_t>(ms);
  raw[0] = static_cast<std::uint8_t>((u_ms >> 40U) & 0xFFU);
  raw[1] = static_cast<std::uint8_t>((u_ms >> 32U) & 0xFFU);
  raw[2] = static_cast<std::uint8_t>((u_ms >> 24U) & 0xFFU);
  raw[3] = static_cast<std::uint8_t>((u_ms >> 16U) & 0xFFU);
  raw[4] = static_cast<std::uint8_t>((u_ms >> 8U) & 0xFFU);
  raw[5] = static_cast<std::uint8_t>(u_ms & 0xFFU);
  raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0FU) | 0x70U);
  raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3FU) | 0x80U);

  std::string out;
  out.reserve(36);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out.push_back('-');
    }
    out.push_back(HEX_DIGITS[(static_cast<unsigned>(raw[i]) >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[raw[i] & 0x0FU]);
  }
  return out;
}

auto parse_int64_field(std::string_view text) -> Result<std::int64_t> {
  std::int64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to parse integer DB column"));
  }
  return value;
}

auto to_u8_vector(const std::vector<std::byte>& bytes) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> out(bytes.size());
  std::transform(bytes.begin(), bytes.end(), out.begin(),
                 [](std::byte byte) { return static_cast<std::uint8_t>(byte); });
  return out;
}

auto hmac_digest(TotpAlgorithm algorithm, std::span<const std::uint8_t> key,
                 std::span<const std::uint8_t> message) -> Result<std::vector<std::uint8_t>> {
  const char* digest_name = nullptr;
  std::size_t expected_len = 0;
  switch (algorithm) {
    case TotpAlgorithm::sha1:
      digest_name = "SHA1";
      expected_len = 20;
      break;
    case TotpAlgorithm::sha256:
      digest_name = "SHA256";
      expected_len = 32;
      break;
    case TotpAlgorithm::sha512:
      digest_name = "SHA512";
      expected_len = 64;
      break;
  }
  if (digest_name == nullptr || expected_len == 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unsupported TOTP algorithm"));
  }

  static EVP_MAC* const cached_mac = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
  if (cached_mac == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OpenSSL HMAC fetch failed"));
  }
  std::unique_ptr<EVP_MAC_CTX, EvpMacCtxDeleter> ctx(EVP_MAC_CTX_new(cached_mac));
  if (!ctx) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OpenSSL HMAC context init failed"));
  }

  std::array<char, 16> digest_buf{};
  const std::string_view name_view(digest_name);
  std::copy(name_view.begin(), name_view.end(), digest_buf.begin());
  const std::array<OSSL_PARAM, 2> params{
      OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest_buf.data(), 0),
      OSSL_PARAM_construct_end(),
  };

  if (EVP_MAC_init(ctx.get(), key.data(), key.size(), params.data()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "OpenSSL HMAC init failed"));
  }
  if (EVP_MAC_update(ctx.get(), message.data(), message.size()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "OpenSSL HMAC update failed"));
  }
  std::vector<std::uint8_t> out(expected_len);
  std::size_t out_len = 0;
  if (EVP_MAC_final(ctx.get(), out.data(), &out_len, out.size()) != 1 || out_len != expected_len) {
    sodium_memzero(out.data(), out.size());
    return std::unexpected(Error::make(ErrorCode::internal, "OpenSSL HMAC final failed"));
  }
  return out;
}

auto load_totp_record(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                      std::string_view principal_id, bool require_enabled)
    -> Result<std::vector<std::uint8_t>> {
  constexpr std::string_view sql =
      "SELECT master_key_id, key_version::text, wrapped_dek, dek_nonce,"
      "       secret_ciphertext, value_nonce, aad_text, enabled::text"
      " FROM totp_factors"
      " WHERE principal_id = $1::uuid"
      " FOR UPDATE";
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "totp factor not found"));
  }
  const bool enabled = (res->text(0, 7) == "t" || res->text(0, 7) == "true");
  if (require_enabled && !enabled) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "totp factor is not enabled"));
  }

  const auto key_version_res = parse_int64_field(res->text(0, 1));
  if (!key_version_res || *key_version_res <= 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid totp key_version"));
  }
  const auto key_version = static_cast<std::uint64_t>(*key_version_res);
  const std::string master_key_id(res->text(0, 0));
  const std::string stored_aad(res->text(0, 6));
  std::string lower_id(principal_id);
  std::transform(lower_id.begin(), lower_id.end(), lower_id.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  const std::string secret_key = "totp:" + lower_id;
  const auto expected_aad = crypto::canonical_aad(secret_key, key_version, master_key_id);
  if (!expected_aad || stored_aad != *expected_aad) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "totp AAD mismatch"));
  }

  auto wrapped_dek = res->bytea(0, 2);
  auto dek_nonce = res->bytea(0, 3);
  auto ciphertext = res->bytea(0, 4);
  auto value_nonce = res->bytea(0, 5);
  if (!wrapped_dek || !dek_nonce || !ciphertext || !value_nonce) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to decode totp bytea columns"));
  }
  if (wrapped_dek->size() != crypto::WRAPPED_DEK_BYTES ||
      dek_nonce->size() != crypto::NONCE_BYTES || value_nonce->size() != crypto::NONCE_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt totp envelope dimensions"));
  }

  crypto::EnvelopeRecord record;
  record.secret_key = secret_key;
  record.key_version = key_version;
  record.master_key_id = master_key_id;
  for (std::size_t i = 0; i < crypto::NONCE_BYTES; ++i) {
    record.dek_nonce[i] = static_cast<std::uint8_t>((*dek_nonce)[i]);
    record.value_nonce[i] = static_cast<std::uint8_t>((*value_nonce)[i]);
  }
  for (std::size_t i = 0; i < crypto::WRAPPED_DEK_BYTES; ++i) {
    record.wrapped_dek[i] = static_cast<std::uint8_t>((*wrapped_dek)[i]);
  }
  record.ciphertext = to_u8_vector(*ciphertext);
  return sealer.open(record);
}

struct JsonValue {
  std::variant<std::monostate, bool, std::string> data;
};

class ClientDataJsonParser {
 public:
  explicit ClientDataJsonParser(std::string_view input) : input_(input) {}

  [[nodiscard]] auto parse_object() -> Result<std::map<std::string, JsonValue, std::less<>>> {
    skip_ws();
    if (!consume('{')) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "clientDataJSON must be a JSON object"));
    }
    std::map<std::string, JsonValue, std::less<>> out;
    skip_ws();
    if (consume('}')) {
      skip_ws();
      if (pos_ != input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "trailing bytes after clientDataJSON"));
      }
      return out;
    }
    for (;;) {
      skip_ws();
      auto key = parse_string();
      if (!key) {
        return std::unexpected(key.error());
      }
      if (out.contains(*key)) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "duplicate key in clientDataJSON"));
      }
      skip_ws();
      if (!consume(':')) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "expected ':' in clientDataJSON"));
      }
      skip_ws();
      JsonValue value;
      if (pos_ < input_.size() && input_[pos_] == '"') {
        auto str = parse_string();
        if (!str) {
          return std::unexpected(str.error());
        }
        value.data = std::move(*str);
      } else if (match_literal("true")) {
        value.data = true;
      } else if (match_literal("false")) {
        value.data = false;
      } else if (match_literal("null")) {
        value.data = std::monostate{};
      } else {
        auto skipped = skip_nested_value();
        if (!skipped) {
          return std::unexpected(skipped.error());
        }
        value.data = std::monostate{};
      }
      out.emplace(std::move(*key), std::move(value));
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume('}')) {
        break;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or '}' in clientDataJSON"));
    }
    skip_ws();
    if (pos_ != input_.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "trailing bytes after clientDataJSON"));
    }
    return out;
  }

 private:
  void skip_ws() noexcept {
    while (pos_ < input_.size()) {
      const char ch = input_[pos_];
      if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  auto consume(char expected) noexcept -> bool {
    if (pos_ < input_.size() && input_[pos_] == expected) {
      ++pos_;
      return true;
    }
    return false;
  }

  auto match_literal(std::string_view lit) noexcept -> bool {
    if (input_.substr(pos_, lit.size()) == lit) {
      pos_ += lit.size();
      return true;
    }
    return false;
  }

  [[nodiscard]] auto parse_hex4() -> Result<std::uint32_t> {
    if (pos_ + 4 > input_.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "truncated unicode escape in clientDataJSON"));
    }
    std::uint32_t val = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      const char ch = input_[pos_++];
      val <<= 4U;
      if (ch >= '0' && ch <= '9') {
        val |= static_cast<std::uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        val |= static_cast<std::uint32_t>(10 + (ch - 'a'));
      } else if (ch >= 'A' && ch <= 'F') {
        val |= static_cast<std::uint32_t>(10 + (ch - 'A'));
      } else {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "invalid hex escape in clientDataJSON"));
      }
    }
    return val;
  }

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (!consume('"')) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected string in clientDataJSON"));
    }
    std::string out;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (static_cast<unsigned char>(ch) < 0x20U) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unescaped control char in clientDataJSON"));
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "truncated escape in clientDataJSON"));
      }
      const char esc = input_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          auto cp = parse_hex4();
          if (!cp) {
            return std::unexpected(cp.error());
          }
          if (*cp == 0x0000U) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "null byte escape rejected in clientDataJSON"));
          }
          if (*cp >= 0xD800U && *cp <= 0xDFFFU) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "surrogate escape unsupported"));
          }
          if (*cp <= 0x7FU) {
            out.push_back(static_cast<char>(*cp));
          } else if (*cp <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (*cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (*cp & 0x3FU)));
          } else {
            out.push_back(static_cast<char>(0xE0U | (*cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((*cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (*cp & 0x3FU)));
          }
          break;
        }
        default:
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "invalid escape in clientDataJSON"));
      }
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "unterminated string in clientDataJSON"));
  }

  [[nodiscard]] auto skip_nested_value() -> Result<void> {
    std::size_t depth = 0;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_];
      if (ch == '"') {
        auto skipped = parse_string();
        if (!skipped) {
          return std::unexpected(skipped.error());
        }
        if (depth == 0) {
          return {};
        }
        continue;
      }
      if (ch == '{' || ch == '[') {
        ++depth;
        if (depth > 8) {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "clientDataJSON nesting too deep"));
        }
        ++pos_;
        continue;
      }
      if (ch == '}' || ch == ']') {
        if (depth == 0) {
          return {};
        }
        --depth;
        ++pos_;
        if (depth == 0) {
          return {};
        }
        continue;
      }
      if (depth == 0 && (ch == ',' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r')) {
        return {};
      }
      ++pos_;
    }
    if (depth != 0) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unterminated nested value in clientDataJSON"));
    }
    return {};
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto validate_client_data(std::string_view client_data_json, std::string_view expected_type,
                          std::span<const std::uint8_t> expected_challenge,
                          std::string_view expected_origin) -> Result<void> {
  if (client_data_json.empty() || client_data_json.size() > MAX_CLIENT_DATA_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid clientDataJSON size"));
  }
  if (expected_challenge.size() != WEBAUTHN_CHALLENGE_BYTES || expected_origin.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid expected WebAuthn challenge or origin"));
  }
  ClientDataJsonParser parser(client_data_json);
  auto obj = parser.parse_object();
  if (!obj) {
    return std::unexpected(obj.error());
  }

  const auto get_string = [&](std::string_view key) -> std::optional<std::string_view> {
    const auto it = obj->find(key);
    if (it == obj->end()) {
      return std::nullopt;
    }
    const auto* str = std::get_if<std::string>(&it->second.data);
    if (str == nullptr) {
      return std::nullopt;
    }
    return *str;
  };

  const auto type_val = get_string("type");
  if (!type_val || *type_val != expected_type) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn clientDataJSON type mismatch"));
  }
  const auto origin_val = get_string("origin");
  if (!origin_val || *origin_val != expected_origin) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn origin mismatch"));
  }
  const auto challenge_b64 = get_string("challenge");
  if (!challenge_b64) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn challenge missing"));
  }
  const auto decoded_challenge = decode_b64url(*challenge_b64);
  if (!decoded_challenge || decoded_challenge->size() != expected_challenge.size()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn challenge encoding invalid"));
  }
  if (sodium_memcmp(decoded_challenge->data(), expected_challenge.data(),
                    expected_challenge.size()) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn challenge mismatch"));
  }

  const auto cross_it = obj->find("crossOrigin");
  if (cross_it != obj->end()) {
    const auto* cross_origin = std::get_if<bool>(&cross_it->second.data);
    if (cross_origin == nullptr || *cross_origin) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "WebAuthn crossOrigin invalid or rejected"));
    }
  }
  return {};
}

void cbor_append_uint(std::vector<std::uint8_t>& out, std::uint8_t major, std::uint64_t val) {
  const auto prefix = static_cast<std::uint8_t>(major << 5U);
  if (val < 24U) {
    out.push_back(static_cast<std::uint8_t>(prefix | val));
  } else if (val <= 0xFFU) {
    out.push_back(static_cast<std::uint8_t>(prefix | 24U));
    out.push_back(static_cast<std::uint8_t>(val));
  } else if (val <= 0xFFFFU) {
    out.push_back(static_cast<std::uint8_t>(prefix | 25U));
    out.push_back(static_cast<std::uint8_t>((val >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(val & 0xFFU));
  } else {
    out.push_back(static_cast<std::uint8_t>(prefix | 26U));
    for (int shift = 24; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>((val >> static_cast<unsigned>(shift)) & 0xFFU));
    }
  }
}

void cbor_append_int(std::vector<std::uint8_t>& out, std::int64_t val) {
  if (val >= 0) {
    cbor_append_uint(out, 0, static_cast<std::uint64_t>(val));
  } else {
    cbor_append_uint(out, 1, static_cast<std::uint64_t>(-(val + 1)));
  }
}

void cbor_append_bytes(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> bytes) {
  cbor_append_uint(out, 2, bytes.size());
  out.insert(out.end(), bytes.begin(), bytes.end());
}

struct ParsedCoseKey {
  std::int64_t kty{0};
  std::int64_t alg{0};
  std::int64_t crv{0};
  std::vector<std::uint8_t> x;
  std::vector<std::uint8_t> y;
};

auto cbor_read_arg(std::span<const std::uint8_t> buf, std::size_t& pos, std::uint8_t addl)
    -> Result<std::uint64_t> {
  if (addl < 24U) {
    return static_cast<std::uint64_t>(addl);
  }
  if (addl == 24U) {
    if (pos + 1 > buf.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated CBOR uint8"));
    }
    return static_cast<std::uint64_t>(buf[pos++]);
  }
  if (addl == 25U) {
    if (pos + 2 > buf.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated CBOR uint16"));
    }
    const std::uint64_t val =
        (static_cast<std::uint64_t>(buf[pos]) << 8U) | static_cast<std::uint64_t>(buf[pos + 1]);
    pos += 2;
    return val;
  }
  if (addl == 26U) {
    if (pos + 4 > buf.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated CBOR uint32"));
    }
    std::uint64_t val = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      val = (val << 8U) | static_cast<std::uint64_t>(buf[pos + i]);
    }
    pos += 4;
    return val;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "unsupported CBOR length"));
}

auto parse_cose_key(std::span<const std::uint8_t> raw) -> Result<ParsedCoseKey> {
  if (raw.empty() || raw.size() > MAX_COSE_KEY_BYTES) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid COSE key size"));
  }
  std::size_t pos = 0;
  const std::uint8_t header = raw[pos++];
  if ((header >> 5U) != 5U) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "COSE key must be a CBOR map"));
  }
  auto count_res = cbor_read_arg(raw, pos, static_cast<std::uint8_t>(header & 0x1FU));
  if (!count_res || *count_res == 0 || *count_res > 16) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid COSE key map entry count"));
  }

  ParsedCoseKey key;
  std::vector<std::int64_t> seen_labels;
  seen_labels.reserve(static_cast<std::size_t>(*count_res));
  for (std::uint64_t i = 0; i < *count_res; ++i) {
    if (pos >= raw.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated COSE key map"));
    }
    const std::uint8_t k_head = raw[pos++];
    const std::uint8_t k_major = static_cast<std::uint8_t>(k_head >> 5U);
    auto k_arg = cbor_read_arg(raw, pos, static_cast<std::uint8_t>(k_head & 0x1FU));
    if (!k_arg || *k_arg > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid COSE map key"));
    }
    std::int64_t label = 0;
    if (k_major == 0U) {
      label = static_cast<std::int64_t>(*k_arg);
    } else if (k_major == 1U) {
      label = -1 - static_cast<std::int64_t>(*k_arg);
    } else {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "COSE map key must be an integer"));
    }
    if (std::find(seen_labels.begin(), seen_labels.end(), label) != seen_labels.end()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "duplicate key in COSE map"));
    }
    seen_labels.push_back(label);

    if (pos >= raw.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "truncated COSE key value"));
    }
    const std::uint8_t v_head = raw[pos++];
    const std::uint8_t v_major = static_cast<std::uint8_t>(v_head >> 5U);
    auto v_arg = cbor_read_arg(raw, pos, static_cast<std::uint8_t>(v_head & 0x1FU));
    if (!v_arg) {
      return std::unexpected(v_arg.error());
    }

    if (v_major == 0U || v_major == 1U) {
      if (*v_arg > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "COSE integer value out of range"));
      }
      const std::int64_t ival = (v_major == 0U) ? static_cast<std::int64_t>(*v_arg)
                                                : (-1 - static_cast<std::int64_t>(*v_arg));
      if (label == 1) {
        key.kty = ival;
      } else if (label == 3) {
        key.alg = ival;
      } else if (label == -1) {
        key.crv = ival;
      }
    } else if (v_major == 2U) {
      if (*v_arg > raw.size() - pos) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "truncated COSE byte string"));
      }
      const std::size_t len = static_cast<std::size_t>(*v_arg);
      if (label == -2) {
        key.x.assign(raw.begin() + static_cast<std::ptrdiff_t>(pos),
                     raw.begin() + static_cast<std::ptrdiff_t>(pos + len));
      } else if (label == -3) {
        key.y.assign(raw.begin() + static_cast<std::ptrdiff_t>(pos),
                     raw.begin() + static_cast<std::ptrdiff_t>(pos + len));
      }
      pos += len;
    } else {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unsupported COSE value major type"));
    }
  }
  if (pos != raw.size()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "trailing bytes after COSE key"));
  }
  return key;
}

auto verify_es256_signature(const ParsedCoseKey& key, std::span<const std::uint8_t> signed_data,
                            std::span<const std::uint8_t> signature) -> Result<void> {
  if (key.kty != 2 || key.crv != 1 || key.x.size() != P256_COORD_BYTES ||
      key.y.size() != P256_COORD_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid COSE ES256 P-256 public key"));
  }
  std::array<std::uint8_t, 1 + P256_COORD_BYTES + P256_COORD_BYTES> uncompressed{};
  uncompressed[0] = 0x04U;
  std::copy(key.x.begin(), key.x.end(), uncompressed.begin() + 1);
  std::copy(key.y.begin(), key.y.end(), uncompressed.begin() + 1 + P256_COORD_BYTES);

  std::unique_ptr<OSSL_PARAM_BLD, OsslParamBldDeleter> bld(OSSL_PARAM_BLD_new());
  if (!bld) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OSSL_PARAM_BLD allocation failed"));
  }
  if (OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) != 1 ||
      OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, uncompressed.data(),
                                       uncompressed.size()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to populate P-256 params"));
  }
  std::unique_ptr<OSSL_PARAM, OsslParamDeleter> params(OSSL_PARAM_BLD_to_param(bld.get()));
  if (!params) {
    return std::unexpected(Error::make(ErrorCode::internal, "OSSL_PARAM_BLD_to_param failed"));
  }
  std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter> pkey_ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  if (!pkey_ctx || EVP_PKEY_fromdata_init(pkey_ctx.get()) <= 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "EVP_PKEY_fromdata_init failed"));
  }
  EVP_PKEY* raw_pkey = nullptr;
  if (EVP_PKEY_fromdata(pkey_ctx.get(), &raw_pkey, EVP_PKEY_PUBLIC_KEY, params.get()) <= 0 ||
      raw_pkey == nullptr) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid P-256 public key"));
  }
  std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(raw_pkey);

  std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> md_ctx(EVP_MD_CTX_new());
  if (!md_ctx) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "EVP_MD_CTX allocation failed"));
  }
  if (EVP_DigestVerifyInit(md_ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1) {
    return std::unexpected(Error::make(ErrorCode::internal, "EVP_DigestVerifyInit failed"));
  }
  const int verified = EVP_DigestVerify(md_ctx.get(), signature.data(), signature.size(),
                                        signed_data.data(), signed_data.size());
  if (verified != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn ES256 signature verification failed"));
  }
  return {};
}

auto verify_ed25519_signature(const ParsedCoseKey& key, std::span<const std::uint8_t> signed_data,
                              std::span<const std::uint8_t> signature) -> Result<void> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (key.kty != 1 || key.crv != 6 || key.x.size() != ED25519_PUB_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid COSE Ed25519 public key"));
  }
  if (signature.size() != crypto_sign_ed25519_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "invalid Ed25519 signature length"));
  }
  if (crypto_sign_ed25519_verify_detached(signature.data(), signed_data.data(), signed_data.size(),
                                          key.x.data()) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn Ed25519 signature verification failed"));
  }
  return {};
}

}  // namespace

AuthRateLimiter::AuthRateLimiter(RateLimitConfig config, Clock clock)
    : config_(config),
      clock_(clock ? std::move(clock) : [] { return std::chrono::steady_clock::now(); }) {
  if (config_.max_entries == 0) {
    config_.max_entries = 1;
  }
  if (config_.max_attempts == 0) {
    config_.max_attempts = 1;
  }
  if (config_.window_seconds <= 0) {
    config_.window_seconds = 60;
  }
  if (config_.base_lockout_seconds <= 0) {
    config_.base_lockout_seconds = 1;
  }
  if (config_.max_lockout_seconds < config_.base_lockout_seconds) {
    config_.max_lockout_seconds = config_.base_lockout_seconds;
  }
}

auto AuthRateLimiter::normalize_key(std::string_view raw_key) const -> std::string {
  constexpr std::size_t MAX_RAW_KEY_BYTES = 128;
  if (raw_key.size() <= MAX_RAW_KEY_BYTES) {
    return std::string(raw_key);
  }
  const auto digest = sha256_string(raw_key);
  std::string hashed = "sha256:";
  hashed.reserve(7 + digest.size() * 2);
  for (const std::uint8_t byte : digest) {
    hashed.push_back(HEX_DIGITS[(static_cast<unsigned>(byte) >> 4U) & 0x0FU]);
    hashed.push_back(HEX_DIGITS[byte & 0x0FU]);
  }
  return hashed;
}

auto AuthRateLimiter::monotonic_now_locked(std::optional<std::int64_t> explicit_now) -> std::int64_t {
  const std::int64_t candidate =
      explicit_now ? *explicit_now
                   : std::chrono::duration_cast<std::chrono::seconds>(clock_().time_since_epoch())
                         .count();
  if (!has_last_monotonic_) {
    has_last_monotonic_ = true;
    last_monotonic_seconds_ = candidate;
    return candidate;
  }
  if (candidate > last_monotonic_seconds_) {
    last_monotonic_seconds_ = candidate;
  }
  return last_monotonic_seconds_;
}

auto AuthRateLimiter::is_expired(const Entry& entry, std::int64_t now_seconds) const noexcept
    -> bool {
  const bool window_done = (now_seconds - entry.window_start_seconds) >= config_.window_seconds;
  const bool lockout_done = entry.locked_until_seconds <= now_seconds;
  return window_done && lockout_done;
}

auto AuthRateLimiter::compute_lockout_seconds(std::uint32_t failure_count) const noexcept
    -> std::int64_t {
  if (failure_count < config_.max_attempts) {
    return 0;
  }
  const std::uint32_t exponent = std::min<std::uint32_t>(failure_count - config_.max_attempts, 30U);
  std::int64_t lockout = config_.base_lockout_seconds;
  for (std::uint32_t i = 0; i < exponent; ++i) {
    if (lockout >= config_.max_lockout_seconds / 2) {
      return config_.max_lockout_seconds;
    }
    lockout *= 2;
  }
  return std::min(lockout, config_.max_lockout_seconds);
}

auto AuthRateLimiter::check_at_locked(std::string_view key, std::int64_t now_seconds)
    -> RateLimitDecision {
  const auto it = index_.find(key);
  if (it == index_.end()) {
    return RateLimitDecision{true, 0, 0};
  }
  Entry& entry = *it->second;
  if (entry.locked_until_seconds > now_seconds) {
    entries_.splice(entries_.end(), entries_, it->second);
    return RateLimitDecision{false, entry.locked_until_seconds - now_seconds, entry.failure_count};
  }
  if (is_expired(entry, now_seconds)) {
    const auto list_it = it->second;
    index_.erase(it);
    entries_.erase(list_it);
    return RateLimitDecision{true, 0, 0};
  }
  entries_.splice(entries_.end(), entries_, it->second);
  return RateLimitDecision{true, 0, entry.failure_count};
}

auto AuthRateLimiter::record_failure_at_locked(std::string_view key, std::int64_t now_seconds)
    -> RateLimitDecision {
  auto it = index_.find(key);
  if (it == index_.end()) {
    while (entries_.size() >= config_.max_entries && !entries_.empty()) {
      index_.erase(entries_.front().key);
      entries_.pop_front();
    }
    entries_.push_back(Entry{std::string(key), 0, now_seconds, 0});
    auto inserted = std::prev(entries_.end());
    it = index_.emplace(std::string_view{inserted->key}, inserted).first;
  } else {
    entries_.splice(entries_.end(), entries_, it->second);
  }
  Entry& entry = *it->second;
  if ((now_seconds - entry.window_start_seconds) >= config_.window_seconds &&
      entry.locked_until_seconds <= now_seconds) {
    entry.failure_count = 0;
    entry.window_start_seconds = now_seconds;
  }
  if (entry.failure_count < std::numeric_limits<std::uint32_t>::max()) {
    ++entry.failure_count;
  }
  const std::int64_t lockout = compute_lockout_seconds(entry.failure_count);
  if (lockout > 0) {
    entry.locked_until_seconds = now_seconds + lockout;
    return RateLimitDecision{false, lockout, entry.failure_count};
  }
  return RateLimitDecision{true, 0, entry.failure_count};
}

auto AuthRateLimiter::check(std::string_view key) -> RateLimitDecision {
  const std::string normalized = normalize_key(key);
  std::scoped_lock lock(mutex_);
  const std::int64_t now_seconds = monotonic_now_locked(std::nullopt);
  return check_at_locked(normalized, now_seconds);
}

auto AuthRateLimiter::check(std::string_view key, std::int64_t now_epoch_seconds)
    -> RateLimitDecision {
  const std::string normalized = normalize_key(key);
  std::scoped_lock lock(mutex_);
  const std::int64_t now_seconds = monotonic_now_locked(now_epoch_seconds);
  return check_at_locked(normalized, now_seconds);
}

auto AuthRateLimiter::record_failure(std::string_view key) -> RateLimitDecision {
  const std::string normalized = normalize_key(key);
  std::scoped_lock lock(mutex_);
  const std::int64_t now_seconds = monotonic_now_locked(std::nullopt);
  return record_failure_at_locked(normalized, now_seconds);
}

auto AuthRateLimiter::record_failure(std::string_view key, std::int64_t now_epoch_seconds)
    -> RateLimitDecision {
  const std::string normalized = normalize_key(key);
  std::scoped_lock lock(mutex_);
  const std::int64_t now_seconds = monotonic_now_locked(now_epoch_seconds);
  return record_failure_at_locked(normalized, now_seconds);
}

void AuthRateLimiter::record_success(std::string_view key) {
  const std::string normalized = normalize_key(key);
  std::scoped_lock lock(mutex_);
  const auto it = index_.find(normalized);
  if (it == index_.end()) {
    return;
  }
  const auto list_it = it->second;
  index_.erase(it);
  entries_.erase(list_it);
}

auto AuthRateLimiter::size() const noexcept -> std::size_t {
  std::scoped_lock lock(mutex_);
  return entries_.size();
}

TotpReplayGuard::TotpReplayGuard(std::size_t max_entries)
    : max_entries_(max_entries == 0 ? 1 : max_entries) {}

auto TotpReplayGuard::accept_step(std::string_view principal_id, std::int64_t time_step) -> bool {
  std::scoped_lock lock(mutex_);
  std::string key(principal_id);
  const auto it = index_.find(key);
  if (it != index_.end()) {
    if (time_step <= it->second->second) {
      return false;
    }
    it->second->second = time_step;
    order_.splice(order_.end(), order_, it->second);
    return true;
  }
  while (order_.size() >= max_entries_ && !order_.empty()) {
    index_.erase(order_.front().first);
    order_.pop_front();
  }
  order_.emplace_back(key, time_step);
  index_.emplace(std::move(key), std::prev(order_.end()));
  return true;
}

auto TotpReplayGuard::last_step(std::string_view principal_id) const -> std::optional<std::int64_t> {
  std::scoped_lock lock(mutex_);
  const auto it = index_.find(std::string(principal_id));
  if (it == index_.end()) {
    return std::nullopt;
  }
  return it->second->second;
}

auto hash_password(std::string_view password) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (password.empty() || is_blank(password)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "password must not be empty or whitespace"));
  }
  if (password.size() > MAX_PASSWORD_LENGTH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "password exceeds maximum length"));
  }
  const auto codepoints = count_utf8_codepoints(password);
  if (!codepoints || *codepoints < MIN_PASSWORD_LENGTH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "password must be at least 12 characters"));
  }

  std::string copy(password);
  std::array<char, crypto_pwhash_STRBYTES> out{};
  const int rc = crypto_pwhash_str(out.data(), copy.data(), copy.size(),
                                   crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                   crypto_pwhash_MEMLIMIT_INTERACTIVE);
  sodium_memzero(copy.data(), copy.size());
  if (rc != 0) {
    sodium_memzero(out.data(), out.size());
    return std::unexpected(Error::make(ErrorCode::internal, "Argon2id password hashing failed"));
  }
  std::string encoded(out.data());
  sodium_memzero(out.data(), out.size());
  return encoded;
}

auto verify_password(std::string_view stored_hash, std::string_view password) noexcept -> bool {
  if (stored_hash.empty() || stored_hash.size() >= crypto_pwhash_STRBYTES || password.empty() ||
      is_blank(password) || password.size() > MAX_PASSWORD_LENGTH) {
    return false;
  }
  if (!ensure_sodium()) {
    return false;
  }
  std::string hash_copy(stored_hash);
  std::string pw_copy(password);
  const int rc = crypto_pwhash_str_verify(hash_copy.c_str(), pw_copy.data(), pw_copy.size());
  sodium_memzero(pw_copy.data(), pw_copy.size());
  sodium_memzero(hash_copy.data(), hash_copy.size());
  return rc == 0;
}

auto compute_totp_code(std::span<const std::uint8_t> secret, std::int64_t epoch_seconds,
                       std::uint64_t period_seconds, std::size_t digits, TotpAlgorithm algorithm)
    -> Result<std::string> {
  if (secret.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "TOTP secret must not be empty"));
  }
  if (period_seconds == 0 || epoch_seconds < 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid TOTP timestamp/period"));
  }
  if (digits < 6 || digits > 8) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "TOTP digits must be in 6..8"));
  }

  const std::uint64_t counter = static_cast<std::uint64_t>(epoch_seconds) / period_seconds;
  std::array<std::uint8_t, 8> counter_bytes{};
  for (std::size_t i = 0; i < 8; ++i) {
    counter_bytes[7 - i] = static_cast<std::uint8_t>((counter >> (i * 8U)) & 0xFFU);
  }
  auto mac = hmac_digest(algorithm, secret, counter_bytes);
  if (!mac) {
    return std::unexpected(mac.error());
  }
  const std::size_t offset = static_cast<std::size_t>(mac->back() & 0x0FU);
  const std::uint32_t binary =
      ((static_cast<std::uint32_t>((*mac)[offset]) & 0x7FU) << 24U) |
      (static_cast<std::uint32_t>((*mac)[offset + 1]) << 16U) |
      (static_cast<std::uint32_t>((*mac)[offset + 2]) << 8U) |
      static_cast<std::uint32_t>((*mac)[offset + 3]);
  sodium_memzero(mac->data(), mac->size());

  std::uint32_t modulus = 1;
  for (std::size_t i = 0; i < digits; ++i) {
    modulus *= 10U;
  }
  const std::uint32_t otp = binary % modulus;
  std::string out(digits, '0');
  std::uint32_t rem = otp;
  for (std::size_t i = digits; i > 0; --i) {
    out[i - 1] = static_cast<char>('0' + (rem % 10U));
    rem /= 10U;
  }
  return out;
}

auto verify_totp_code(std::span<const std::uint8_t> secret, std::string_view code,
                      std::int64_t epoch_seconds, std::optional<std::int64_t> last_used_step,
                      std::int64_t drift_steps, std::uint64_t period_seconds, std::size_t digits,
                      TotpAlgorithm algorithm) -> Result<std::int64_t> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (drift_steps < 0 || drift_steps > 5 || period_seconds == 0 || epoch_seconds < 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid TOTP verify options"));
  }
  if (code.size() != digits || !std::all_of(code.begin(), code.end(), [](unsigned char ch) {
        return ch >= '0' && ch <= '9';
      })) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid TOTP code format"));
  }

  const std::int64_t current_step =
      static_cast<std::int64_t>(static_cast<std::uint64_t>(epoch_seconds) / period_seconds);
  std::optional<std::int64_t> matched_step;
  for (std::int64_t delta = -drift_steps; delta <= drift_steps; ++delta) {
    const std::int64_t step = current_step + delta;
    if (step < 0) {
      continue;
    }
    const std::int64_t step_epoch = step * static_cast<std::int64_t>(period_seconds);
    auto expected = compute_totp_code(secret, step_epoch, period_seconds, digits, algorithm);
    if (!expected) {
      return std::unexpected(expected.error());
    }
    const bool matches = (sodium_memcmp(expected->data(), code.data(), digits) == 0);
    sodium_memzero(expected->data(), expected->size());
    if (matches) {
      if (last_used_step && step <= *last_used_step) {
        return std::unexpected(
            Error::make(ErrorCode::permission_denied, "TOTP code replay rejected"));
      }
      matched_step = step;
    }
  }
  if (!matched_step) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "TOTP verification failed"));
  }
  return *matched_step;
}

auto generate_totp_secret() -> Result<std::array<std::uint8_t, TOTP_SECRET_BYTES>> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, TOTP_SECRET_BYTES> secret{};
  randombytes_buf(secret.data(), secret.size());
  return secret;
}

auto enroll_totp_factor(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                        std::string_view principal_id, std::span<const std::uint8_t> secret,
                        std::uint64_t key_version) -> Result<TotpEnrollment> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (secret.empty() || key_version == 0 ||
      key_version > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "TOTP secret and key_version must be valid"));
  }
  std::string lower_id(principal_id);
  std::transform(lower_id.begin(), lower_id.end(), lower_id.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  const std::string secret_key = "totp:" + lower_id;
  auto sealed = sealer.seal(secret_key, key_version, secret);
  if (!sealed) {
    return std::unexpected(sealed.error());
  }
  auto aad = crypto::canonical_aad(secret_key, key_version, sealed->master_key_id);
  if (!aad) {
    return std::unexpected(aad.error());
  }

  constexpr std::string_view sql =
      "INSERT INTO totp_factors ("
      "  principal_id, master_key_id, key_version, cipher_algorithm,"
      "  wrapped_dek, dek_nonce, secret_ciphertext, value_nonce, aad_text,"
      "  enabled, verified_at"
      ") VALUES ("
      "  $1::uuid, $2, $3::int, 'XChaCha20-Poly1305',"
      "  $4::bytea, $5::bytea, $6::bytea, $7::bytea, $8,"
      "  false, NULL"
      ") ON CONFLICT (principal_id) DO UPDATE SET"
      "  master_key_id = EXCLUDED.master_key_id,"
      "  key_version = EXCLUDED.key_version,"
      "  cipher_algorithm = EXCLUDED.cipher_algorithm,"
      "  wrapped_dek = EXCLUDED.wrapped_dek,"
      "  dek_nonce = EXCLUDED.dek_nonce,"
      "  secret_ciphertext = EXCLUDED.secret_ciphertext,"
      "  value_nonce = EXCLUDED.value_nonce,"
      "  aad_text = EXCLUDED.aad_text,"
      "  enabled = false,"
      "  verified_at = NULL";

  const std::array<db::PgParam, 8> params{
      db::PgParam::text(lower_id),
      db::PgParam::text(sealed->master_key_id),
      db::PgParam::int32(static_cast<std::int32_t>(key_version)),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(sealed->wrapped_dek))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(sealed->dek_nonce))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(sealed->ciphertext))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(sealed->value_nonce))),
      db::PgParam::text(*aad),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return TotpEnrollment{std::move(lower_id), sealed->master_key_id, key_version, *aad};
}

auto confirm_totp_enrollment(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                             std::string_view principal_id, std::string_view code,
                             std::int64_t epoch_seconds) -> Result<std::int64_t> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto secret = load_totp_record(tx, sealer, principal_id, false);
  if (!secret) {
    return std::unexpected(secret.error());
  }
  const auto step = verify_totp_code(*secret, code, epoch_seconds, std::nullopt);
  sodium_memzero(secret->data(), secret->size());
  if (!step) {
    return std::unexpected(step.error());
  }
  constexpr std::string_view update_sql =
      "UPDATE totp_factors SET enabled = true, verified_at = now() WHERE principal_id = $1::uuid";
  const std::array<db::PgParam, 1> params{db::PgParam::text(principal_id)};
  auto res = tx.exec_params(update_sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return *step;
}

auto verify_totp_factor(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                        std::string_view principal_id, std::string_view code,
                        std::int64_t epoch_seconds, std::optional<std::int64_t> last_used_step,
                        TotpReplayGuard* replay_guard) -> Result<std::int64_t> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto secret = load_totp_record(tx, sealer, principal_id, true);
  if (!secret) {
    return std::unexpected(secret.error());
  }
  std::optional<std::int64_t> effective_last = last_used_step;
  if (replay_guard != nullptr) {
    const auto guarded = replay_guard->last_step(principal_id);
    if (guarded && (!effective_last || *guarded > *effective_last)) {
      effective_last = guarded;
    }
  }
  const auto step = verify_totp_code(*secret, code, epoch_seconds, effective_last);
  sodium_memzero(secret->data(), secret->size());
  if (!step) {
    return std::unexpected(step.error());
  }
  if (replay_guard != nullptr && !replay_guard->accept_step(principal_id, *step)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "TOTP code replay rejected"));
  }
  return *step;
}

auto generate_recovery_codes(std::size_t count) -> Result<std::vector<std::string>> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (count == 0 || count > MAX_RECOVERY_CODES_BATCH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "recovery code count must be in 1..32"));
  }
  std::vector<std::string> codes;
  codes.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::array<std::uint8_t, RECOVERY_CODE_RANDOM_BYTES> raw{};
    randombytes_buf(raw.data(), raw.size());
    std::string formatted;
    formatted.reserve(24);
    for (std::size_t b = 0; b < raw.size(); ++b) {
      if (b > 0 && b % 2 == 0) {
        formatted.push_back('-');
      }
      formatted.push_back(HEX_DIGITS[(static_cast<unsigned>(raw[b]) >> 4U) & 0x0FU]);
      formatted.push_back(HEX_DIGITS[raw[b] & 0x0FU]);
    }
    sodium_memzero(raw.data(), raw.size());
    codes.push_back(std::move(formatted));
  }
  return codes;
}

auto hash_recovery_code(std::string_view code)
    -> Result<std::array<std::uint8_t, RECOVERY_CODE_HASH_BYTES>> {
  std::string normalized;
  normalized.reserve(code.size());
  for (const char ch : code) {
    if (ch == '-' || ch == ' ' || ch == '\t') {
      continue;
    }
    const auto uch = static_cast<unsigned char>(ch);
    normalized.push_back(static_cast<char>(std::tolower(uch)));
  }
  if (normalized.size() < 8) {
    sodium_memzero(normalized.data(), normalized.size());
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "recovery code too short after normalization"));
  }
  const auto digest = sha256_string(normalized);
  sodium_memzero(normalized.data(), normalized.size());
  return digest;
}

auto store_recovery_codes(db::PgTransaction& tx, std::string_view principal_id,
                          std::span<const std::string> codes) -> Result<std::size_t> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (codes.empty() || codes.size() > MAX_RECOVERY_CODES_BATCH) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "recovery code batch must be in 1..32"));
  }
  constexpr std::string_view del_sql = "DELETE FROM recovery_codes WHERE principal_id = $1::uuid";
  const std::array<db::PgParam, 1> del_params{db::PgParam::text(principal_id)};
  auto del_res = tx.exec_params(del_sql, del_params);
  if (!del_res) {
    return std::unexpected(del_res.error());
  }

  constexpr std::string_view ins_sql =
      "INSERT INTO recovery_codes (id, principal_id, code_hash)"
      " VALUES ($1::uuid, $2::uuid, $3::bytea)";
  for (const auto& code : codes) {
    auto hash = hash_recovery_code(code);
    if (!hash) {
      return std::unexpected(hash.error());
    }
    auto id = generate_uuid_v7();
    if (!id) {
      return std::unexpected(id.error());
    }
    const std::array<db::PgParam, 3> params{
        db::PgParam::text(*id),
        db::PgParam::text(principal_id),
        db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(*hash))),
    };
    auto ins_res = tx.exec_params(ins_sql, params);
    if (!ins_res) {
      return std::unexpected(ins_res.error());
    }
  }
  return codes.size();
}

auto consume_recovery_code(db::PgTransaction& tx, std::string_view principal_id,
                           std::string_view code) -> Result<std::string> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  auto hash = hash_recovery_code(code);
  if (!hash) {
    return std::unexpected(hash.error());
  }
  constexpr std::string_view sql =
      "UPDATE recovery_codes"
      " SET used_at = now()"
      " WHERE principal_id = $1::uuid AND code_hash = $2::bytea AND used_at IS NULL"
      " RETURNING id::text";
  const std::array<db::PgParam, 2> params{
      db::PgParam::text(principal_id),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(*hash))),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "invalid or already used recovery code"));
  }
  return std::string(res->text(0, 0));
}

auto generate_webauthn_challenge() -> Result<std::array<std::uint8_t, WEBAUTHN_CHALLENGE_BYTES>> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::array<std::uint8_t, WEBAUTHN_CHALLENGE_BYTES> challenge{};
  randombytes_buf(challenge.data(), challenge.size());
  return challenge;
}

auto encode_cose_es256_public_key(std::span<const std::uint8_t> x_coord,
                                  std::span<const std::uint8_t> y_coord)
    -> Result<std::vector<std::uint8_t>> {
  if (x_coord.size() != P256_COORD_BYTES || y_coord.size() != P256_COORD_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "ES256 coordinates must be 32 bytes each"));
  }
  std::vector<std::uint8_t> out;
  cbor_append_uint(out, 5, 5);
  cbor_append_int(out, 1);
  cbor_append_int(out, 2);
  cbor_append_int(out, 3);
  cbor_append_int(out, COSE_ALG_ES256);
  cbor_append_int(out, -1);
  cbor_append_int(out, 1);
  cbor_append_int(out, -2);
  cbor_append_bytes(out, x_coord);
  cbor_append_int(out, -3);
  cbor_append_bytes(out, y_coord);
  return out;
}

auto encode_cose_ed25519_public_key(std::span<const std::uint8_t> public_key)
    -> Result<std::vector<std::uint8_t>> {
  if (public_key.size() != ED25519_PUB_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Ed25519 public key must be 32 bytes"));
  }
  std::vector<std::uint8_t> out;
  cbor_append_uint(out, 5, 4);
  cbor_append_int(out, 1);
  cbor_append_int(out, 1);
  cbor_append_int(out, 3);
  cbor_append_int(out, COSE_ALG_EDDSA);
  cbor_append_int(out, -1);
  cbor_append_int(out, 6);
  cbor_append_int(out, -2);
  cbor_append_bytes(out, public_key);
  return out;
}

auto parse_authenticator_data(std::span<const std::uint8_t> raw) -> Result<AuthenticatorData> {
  if (raw.size() < MIN_AUTHENTICATOR_DATA_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "authenticatorData shorter than 37 bytes"));
  }
  AuthenticatorData parsed;
  std::copy_n(raw.begin(), WEBAUTHN_RP_ID_HASH_BYTES, parsed.rp_id_hash.begin());
  parsed.flags = raw[32];
  parsed.sign_count = (static_cast<std::uint32_t>(raw[33]) << 24U) |
                      (static_cast<std::uint32_t>(raw[34]) << 16U) |
                      (static_cast<std::uint32_t>(raw[35]) << 8U) |
                      static_cast<std::uint32_t>(raw[36]);
  return parsed;
}

auto validate_webauthn_registration(std::span<const std::uint8_t> expected_challenge,
                                    std::string_view expected_origin,
                                    std::string_view expected_rp_id,
                                    std::string_view client_data_json,
                                    std::span<const std::uint8_t> authenticator_data,
                                    bool require_user_verification) -> Result<AuthenticatorData> {
  if (expected_rp_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected_rp_id must be non-empty"));
  }
  auto cd_ok = validate_client_data(client_data_json, "webauthn.create", expected_challenge,
                                    expected_origin);
  if (!cd_ok) {
    return std::unexpected(cd_ok.error());
  }
  auto parsed = parse_authenticator_data(authenticator_data);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  const auto expected_rp_hash = sha256_string(expected_rp_id);
  if (sodium_memcmp(parsed->rp_id_hash.data(), expected_rp_hash.data(),
                    WEBAUTHN_RP_ID_HASH_BYTES) != 0) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "WebAuthn rpIdHash mismatch"));
  }
  if ((parsed->flags & WEBAUTHN_FLAG_UP) == 0U) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn user presence flag missing"));
  }
  if (require_user_verification && (parsed->flags & WEBAUTHN_FLAG_UV) == 0U) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn user verification flag missing"));
  }
  return *parsed;
}

auto verify_webauthn_assertion(const WebAuthnAssertionInput& input) -> Result<AuthenticatorData> {
  if (input.expected_rp_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected_rp_id must be non-empty"));
  }
  if (input.stored_sign_count < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "stored_sign_count must be non-negative"));
  }
  auto cd_ok = validate_client_data(input.client_data_json, "webauthn.get",
                                    input.expected_challenge, input.expected_origin);
  if (!cd_ok) {
    return std::unexpected(cd_ok.error());
  }
  auto parsed = parse_authenticator_data(input.authenticator_data);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  const auto expected_rp_hash = sha256_string(input.expected_rp_id);
  if (sodium_memcmp(parsed->rp_id_hash.data(), expected_rp_hash.data(),
                    WEBAUTHN_RP_ID_HASH_BYTES) != 0) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "WebAuthn rpIdHash mismatch"));
  }
  if ((parsed->flags & WEBAUTHN_FLAG_UP) == 0U) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn user presence flag missing"));
  }
  if (input.require_user_verification && (parsed->flags & WEBAUTHN_FLAG_UV) == 0U) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "WebAuthn user verification flag missing"));
  }
  if ((input.stored_sign_count > 0 || parsed->sign_count > 0) &&
      static_cast<std::int64_t>(parsed->sign_count) <= input.stored_sign_count) {
    return std::unexpected(Error::make(ErrorCode::permission_denied,
                                       "WebAuthn sign_count regression (possible clone)"));
  }

  auto cose_key = parse_cose_key(input.public_key_cose);
  if (!cose_key) {
    return std::unexpected(cose_key.error());
  }
  const auto client_hash = sha256_string(input.client_data_json);
  std::vector<std::uint8_t> signed_data;
  signed_data.reserve(input.authenticator_data.size() + client_hash.size());
  signed_data.insert(signed_data.end(), input.authenticator_data.begin(),
                     input.authenticator_data.end());
  signed_data.insert(signed_data.end(), client_hash.begin(), client_hash.end());

  Result<void> sig_res;
  if (cose_key->alg == COSE_ALG_ES256) {
    sig_res = verify_es256_signature(*cose_key, signed_data, input.signature);
  } else if (cose_key->alg == COSE_ALG_EDDSA) {
    sig_res = verify_ed25519_signature(*cose_key, signed_data, input.signature);
  } else {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "unsupported WebAuthn COSE algorithm"));
  }
  if (!sig_res) {
    return std::unexpected(sig_res.error());
  }
  return *parsed;
}

auto store_webauthn_credential(db::PgTransaction& tx, std::string_view principal_id,
                               std::span<const std::uint8_t> credential_id,
                               std::span<const std::uint8_t> public_key_cose,
                               std::int64_t initial_sign_count, std::string_view friendly_name)
    -> Result<std::string> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (credential_id.empty() || public_key_cose.empty() || initial_sign_count < 0 ||
      friendly_name.empty() || is_blank(friendly_name)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid webauthn credential parameters"));
  }
  auto cose_check = parse_cose_key(public_key_cose);
  if (!cose_check || (cose_check->alg != COSE_ALG_ES256 && cose_check->alg != COSE_ALG_EDDSA)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "public_key_cose must be ES256 or Ed25519"));
  }
  auto id = generate_uuid_v7();
  if (!id) {
    return std::unexpected(id.error());
  }
  constexpr std::string_view sql =
      "INSERT INTO webauthn_credentials ("
      "  id, principal_id, credential_id, public_key_cose, sign_count, friendly_name"
      ") VALUES ($1::uuid, $2::uuid, $3::bytea, $4::bytea, $5::bigint, $6)"
      " RETURNING id::text";
  const std::array<db::PgParam, 6> params{
      db::PgParam::text(*id),
      db::PgParam::text(principal_id),
      db::PgParam::binary(as_bytes(credential_id)),
      db::PgParam::binary(as_bytes(public_key_cose)),
      db::PgParam::int64(initial_sign_count),
      db::PgParam::text(friendly_name),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "webauthn_credentials INSERT returned no id"));
  }
  return std::string(res->text(0, 0));
}

auto verify_and_update_webauthn_assertion(
    db::PgTransaction& tx, std::span<const std::uint8_t> credential_id,
    std::span<const std::uint8_t> expected_challenge, std::string_view expected_origin,
    std::string_view expected_rp_id, std::string_view client_data_json,
    std::span<const std::uint8_t> authenticator_data, std::span<const std::uint8_t> signature,
    bool require_user_verification) -> Result<WebAuthnAssertionResult> {
  if (credential_id.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "credential_id must be non-empty"));
  }
  constexpr std::string_view sql =
      "SELECT wc.id::text, wc.principal_id::text, wc.public_key_cose, wc.sign_count::text,"
      "       p.status"
      " FROM webauthn_credentials wc"
      " JOIN principals p ON p.id = wc.principal_id"
      " WHERE wc.credential_id = $1::bytea"
      " FOR UPDATE OF wc";
  const std::array<db::PgParam, 1> params{db::PgParam::binary(as_bytes(credential_id))};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "webauthn credential not found"));
  }
  if (res->text(0, 4) != "active") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "principal is not active"));
  }
  const std::string row_id(res->text(0, 0));
  const std::string principal_id(res->text(0, 1));
  auto cose_bytes = res->bytea(0, 2);
  auto stored_count = parse_int64_field(res->text(0, 3));
  if (!cose_bytes || !stored_count) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "failed to decode stored webauthn credential"));
  }
  const auto cose_u8 = to_u8_vector(*cose_bytes);
  const WebAuthnAssertionInput input{
      expected_challenge, expected_origin, expected_rp_id, client_data_json,
      authenticator_data, signature,       cose_u8,          *stored_count,
      require_user_verification,
  };
  auto verified = verify_webauthn_assertion(input);
  if (!verified) {
    return std::unexpected(verified.error());
  }

  constexpr std::string_view update_sql =
      "UPDATE webauthn_credentials SET sign_count = $2::bigint, last_used_at = now()"
      " WHERE id = $1::uuid";
  const std::array<db::PgParam, 2> update_params{
      db::PgParam::text(row_id),
      db::PgParam::int64(static_cast<std::int64_t>(verified->sign_count)),
  };
  auto upd = tx.exec_params(update_sql, update_params);
  if (!upd) {
    return std::unexpected(upd.error());
  }
  return WebAuthnAssertionResult{
      principal_id,
      verified->sign_count,
      (verified->flags & WEBAUTHN_FLAG_UV) != 0U,
  };
}

}  // namespace cms::auth
