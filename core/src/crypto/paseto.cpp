#include <cms/crypto/paseto.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <sodium.h>

namespace cms::crypto {
namespace {

constexpr int BASE64_VARIANT = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
constexpr std::size_t MAX_PASETO_TOKEN_BYTES = 16384;
constexpr std::size_t MAX_ASSERTION_CAPS = 128;
constexpr std::size_t MAX_AUTH_METHOD_BYTES = 64;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

void append_le64(std::string& out, std::uint64_t value) {
  for (unsigned shift = 0; shift < 64; shift += 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xFFU));
  }
}

auto is_b64url_char(char ch) noexcept -> bool {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
         ch == '-' || ch == '_';
}

auto encode_b64url(std::string_view raw) -> std::optional<std::string> {
  const auto max_len = sodium_base64_encoded_len(raw.size(), BASE64_VARIANT);
  std::string out(max_len, '\0');
  const auto* written = sodium_bin2base64(
      out.data(), out.size(),
      raw.empty() ? nullptr : reinterpret_cast<const unsigned char*>(raw.data()), raw.size(),
      BASE64_VARIANT);
  if (written == nullptr) {
    return std::nullopt;
  }
  out.resize(std::string_view{written}.size());
  return out;
}

auto decode_b64url(std::string_view encoded) -> std::optional<std::string> {
  if (encoded.empty()) {
    return std::nullopt;
  }
  for (const char ch : encoded) {
    if (!is_b64url_char(ch)) {
      return std::nullopt;
    }
  }
  if (encoded.size() % 4 == 1) {
    return std::nullopt;
  }
  std::string decoded(encoded.size(), '\0');
  std::size_t actual_len = 0;
  const char* b64_end = nullptr;
  if (sodium_base642bin(reinterpret_cast<unsigned char*>(decoded.data()), decoded.size(),
                        encoded.data(), encoded.size(), nullptr, &actual_len, &b64_end,
                        BASE64_VARIANT) != 0) {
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

void append_json_string(std::string& out, std::string_view value) {
  out.push_back('"');
  for (const char ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (byte < 0x20U) {
          const auto ubyte = static_cast<unsigned int>(byte);
          out.append("\\u00");
          out.push_back(HEX_DIGITS[(ubyte >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[ubyte & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

struct JsonValue {
  using Array = std::vector<JsonValue>;
  using Object = std::map<std::string, JsonValue, std::less<>>;
  std::variant<std::monostate, std::string, std::int64_t, Array, Object> data;
};

void append_utf8(std::string& out, std::uint32_t codepoint) {
  if (codepoint <= 0x7FU) {
    out.push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FFU) {
    out.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
    out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  } else if (codepoint <= 0xFFFFU) {
    out.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  }
}

class StrictJsonParser {
 public:
  explicit StrictJsonParser(std::string_view input) : input_(input) {}

  [[nodiscard]] auto parse_object() -> Result<JsonValue::Object> {
    skip_ws();
    if (!consume('{')) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected JSON object start"));
    }
    JsonValue::Object obj;
    skip_ws();
    if (consume('}')) {
      skip_ws();
      if (pos_ != input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unexpected trailing bytes in JSON"));
      }
      return obj;
    }
    for (;;) {
      skip_ws();
      auto key = parse_string();
      if (!key) {
        return std::unexpected(key.error());
      }
      if (obj.contains(*key)) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "duplicate key in JSON object"));
      }
      skip_ws();
      if (!consume(':')) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "expected ':' after JSON object key"));
      }
      auto value = parse_value();
      if (!value) {
        return std::unexpected(value.error());
      }
      obj.emplace(std::move(*key), std::move(*value));
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume('}')) {
        break;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or '}' in JSON object"));
    }
    skip_ws();
    if (pos_ != input_.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unexpected trailing bytes in JSON"));
    }
    return obj;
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

  [[nodiscard]] auto parse_hex4() -> Result<std::uint32_t> {
    if (pos_ + 4 > input_.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "truncated unicode escape in JSON"));
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      const char ch = input_[pos_++];
      value <<= 4U;
      if (ch >= '0' && ch <= '9') {
        value |= static_cast<std::uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        value |= static_cast<std::uint32_t>(10 + (ch - 'a'));
      } else if (ch >= 'A' && ch <= 'F') {
        value |= static_cast<std::uint32_t>(10 + (ch - 'A'));
      } else {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "invalid hex digit in JSON unicode escape"));
      }
    }
    return value;
  }

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (!consume('"')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON string"));
    }
    std::string result;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      const auto byte = static_cast<unsigned char>(ch);
      if (ch == '"') {
        return result;
      }
      if (byte < 0x20U) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unescaped control character in JSON string"));
      }
      if (ch != '\\') {
        result.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "truncated escape sequence in JSON string"));
      }
      const char esc = input_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          result.push_back(esc);
          break;
        case 'b':
          result.push_back('\b');
          break;
        case 'f':
          result.push_back('\f');
          break;
        case 'n':
          result.push_back('\n');
          break;
        case 'r':
          result.push_back('\r');
          break;
        case 't':
          result.push_back('\t');
          break;
        case 'u': {
          auto first = parse_hex4();
          if (!first) {
            return std::unexpected(first.error());
          }
          if (*first == 0x0000U) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "embedded NUL escape not permitted in JSON"));
          }
          if (*first >= 0xD800U && *first <= 0xDBFFU) {
            if (!consume('\\') || !consume('u')) {
              return std::unexpected(
                  Error::make(ErrorCode::invalid_argument, "unpaired high surrogate in JSON"));
            }
            auto second = parse_hex4();
            if (!second || *second < 0xDC00U || *second > 0xDFFFU) {
              return std::unexpected(
                  Error::make(ErrorCode::invalid_argument, "invalid low surrogate in JSON"));
            }
            const auto codepoint =
                0x10000U + (((*first - 0xD800U) << 10U) | (*second - 0xDC00U));
            append_utf8(result, codepoint);
          } else if (*first >= 0xDC00U && *first <= 0xDFFFU) {
            return std::unexpected(
                Error::make(ErrorCode::invalid_argument, "unpaired low surrogate in JSON"));
          } else {
            append_utf8(result, *first);
          }
          break;
        }
        default:
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "invalid escape character in JSON string"));
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON string"));
  }

  [[nodiscard]] auto parse_int64() -> Result<std::int64_t> {
    const std::size_t start = pos_;
    if (pos_ < input_.size() && input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid JSON integer"));
    }
    if (input_[pos_] == '0' && pos_ + 1 < input_.size() && input_[pos_ + 1] >= '0' &&
        input_[pos_ + 1] <= '9') {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "leading zero in JSON integer"));
    }
    while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
      ++pos_;
    }
    if (pos_ < input_.size() &&
        (input_[pos_] == '.' || input_[pos_] == 'e' || input_[pos_] == 'E')) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "floating-point number not permitted in claims"));
    }
    std::int64_t value = 0;
    const auto slice = input_.substr(start, pos_ - start);
    const auto [ptr, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), value);
    if (ec != std::errc{} || ptr != slice.data() + slice.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "JSON integer out of range"));
    }
    return value;
  }

  [[nodiscard]] auto parse_array() -> Result<JsonValue::Array> {
    if (!consume('[')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON array"));
    }
    JsonValue::Array arr;
    skip_ws();
    if (consume(']')) {
      return arr;
    }
    for (;;) {
      skip_ws();
      auto str = parse_string();
      if (!str) {
        return std::unexpected(str.error());
      }
      arr.push_back(JsonValue{std::move(*str)});
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume(']')) {
        return arr;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or ']' in JSON array"));
    }
  }

  [[nodiscard]] auto parse_value() -> Result<JsonValue> {
    skip_ws();
    if (pos_ >= input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "unexpected end of JSON"));
    }
    const char ch = input_[pos_];
    if (ch == '"') {
      auto str = parse_string();
      if (!str) {
        return std::unexpected(str.error());
      }
      return JsonValue{std::move(*str)};
    }
    if (ch == '[') {
      auto arr = parse_array();
      if (!arr) {
        return std::unexpected(arr.error());
      }
      return JsonValue{std::move(*arr)};
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      auto num = parse_int64();
      if (!num) {
        return std::unexpected(num.error());
      }
      return JsonValue{*num};
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "unsupported JSON value type in assertion"));
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto get_string_claim(const JsonValue::Object& obj, std::string_view key) -> Result<std::string> {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "missing required claim: " + std::string{key}));
  }
  const auto* str = std::get_if<std::string>(&it->second.data);
  if (str == nullptr || str->empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "claim must be a non-empty string: " + std::string{key}));
  }
  return *str;
}

auto get_int64_claim(const JsonValue::Object& obj, std::string_view key) -> Result<std::int64_t> {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "missing required claim: " + std::string{key}));
  }
  const auto* num = std::get_if<std::int64_t>(&it->second.data);
  if (num == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "claim must be an integer: " + std::string{key}));
  }
  return *num;
}

auto validate_claims_for_mint(const AssertionClaims& claims) -> Result<void> {
  std::string errors;
  auto require_non_empty = [&errors](std::string_view name, std::string_view value) {
    if (value.empty()) {
      if (!errors.empty()) {
        errors.append(", ");
      }
      errors.append(name);
    }
  };
  require_non_empty("iss", claims.iss);
  require_non_empty("aud", claims.aud);
  require_non_empty("sub", claims.sub);
  require_non_empty("actor_kind", claims.actor_kind);
  require_non_empty("jti", claims.jti);
  require_non_empty("peer_san", claims.peer_san);
  require_non_empty("kid", claims.kid);
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "missing required assertion claims: " + errors));
  }
  if (claims.iat < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion iat must be non-negative"));
  }
  if (claims.exp <= claims.iat) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion exp must be greater than iat"));
  }
  const auto ttl =
      static_cast<std::uint64_t>(claims.exp) - static_cast<std::uint64_t>(claims.iat);
  if (ttl > static_cast<std::uint64_t>(MAX_ASSERTION_TTL_SECONDS)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion TTL exceeds 300 seconds"));
  }
  if (claims.caps.size() > MAX_ASSERTION_CAPS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion caps count exceeds 128"));
  }
  if (claims.step_up_exp < 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion step_up_exp must be non-negative"));
  }
  if (claims.auth_method.size() > MAX_AUTH_METHOD_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "assertion auth_method exceeds 64 bytes"));
  }
  for (const char ch : claims.auth_method) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || byte == 0x7FU) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "assertion auth_method contains control characters"));
    }
  }
  return {};
}

auto encode_claims_json(const AssertionClaims& claims) -> std::string {
  std::string out;
  out.reserve(320);
  out.append("{\"actor_kind\":");
  append_json_string(out, claims.actor_kind);
  out.append(",\"aud\":");
  append_json_string(out, claims.aud);
  out.append(",\"auth_method\":");
  append_json_string(out, claims.auth_method);
  out.append(",\"caps\":[");
  for (std::size_t i = 0; i < claims.caps.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    append_json_string(out, claims.caps[i]);
  }
  out.append("],\"exp\":");
  out.append(std::to_string(claims.exp));
  out.append(",\"iat\":");
  out.append(std::to_string(claims.iat));
  out.append(",\"iss\":");
  append_json_string(out, claims.iss);
  out.append(",\"jti\":");
  append_json_string(out, claims.jti);
  out.append(",\"kid\":");
  append_json_string(out, claims.kid);
  out.append(",\"peer_san\":");
  append_json_string(out, claims.peer_san);
  out.append(",\"step_up_exp\":");
  out.append(std::to_string(claims.step_up_exp));
  out.append(",\"sub\":");
  append_json_string(out, claims.sub);
  out.push_back('}');
  return out;
}

auto encode_footer_json(std::string_view kid) -> std::string {
  std::string out;
  out.append("{\"kid\":");
  append_json_string(out, kid);
  out.push_back('}');
  return out;
}

}  // namespace

auto Ed25519Keypair::generate() -> Result<Ed25519Keypair> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES> pub{};
  std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES> sec{};
  if (crypto_sign_ed25519_keypair(pub.data(), sec.data()) != 0) {
    sodium_memzero(sec.data(), sec.size());
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "failed to generate Ed25519 keypair"));
  }
  Ed25519Keypair pair{pub, sec};
  sodium_memzero(sec.data(), sec.size());
  return pair;
}

auto Ed25519Keypair::from_seed(std::span<const std::uint8_t> seed) -> Result<Ed25519Keypair> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  if (seed.size() != ED25519_SEED_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Ed25519 seed must be exactly 32 bytes"));
  }
  std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES> pub{};
  std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES> sec{};
  if (crypto_sign_ed25519_seed_keypair(pub.data(), sec.data(), seed.data()) != 0) {
    sodium_memzero(sec.data(), sec.size());
    return std::unexpected(
        Error::make(ErrorCode::internal, "failed to derive Ed25519 keypair from seed"));
  }
  Ed25519Keypair pair{pub, sec};
  sodium_memzero(sec.data(), sec.size());
  return pair;
}

auto Ed25519Keypair::from_secret_key(std::span<const std::uint8_t> secret_key)
    -> Result<Ed25519Keypair> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  if (secret_key.size() != ED25519_SECRET_KEY_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Ed25519 secret key must be exactly 64 bytes"));
  }
  std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES> pub{};
  std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES> sec{};
  std::copy(secret_key.begin(), secret_key.end(), sec.begin());
  if (crypto_sign_ed25519_sk_to_pk(pub.data(), sec.data()) != 0) {
    sodium_memzero(sec.data(), sec.size());
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid Ed25519 secret key"));
  }
  Ed25519Keypair pair{pub, sec};
  sodium_memzero(sec.data(), sec.size());
  return pair;
}

Ed25519Keypair::Ed25519Keypair(
    const std::array<std::uint8_t, ED25519_PUBLIC_KEY_BYTES>& public_key,
    const std::array<std::uint8_t, ED25519_SECRET_KEY_BYTES>& secret_key)
    : public_key_(public_key), secret_key_(secret_key) {}

Ed25519Keypair::Ed25519Keypair(const Ed25519Keypair& other)
    : public_key_(other.public_key_), secret_key_(other.secret_key_) {}

auto Ed25519Keypair::operator=(const Ed25519Keypair& other) -> Ed25519Keypair& {
  if (this != &other) {
    wipe();
    public_key_ = other.public_key_;
    secret_key_ = other.secret_key_;
  }
  return *this;
}

Ed25519Keypair::Ed25519Keypair(Ed25519Keypair&& other) noexcept
    : public_key_(other.public_key_), secret_key_(other.secret_key_) {
  other.wipe();
}

auto Ed25519Keypair::operator=(Ed25519Keypair&& other) noexcept -> Ed25519Keypair& {
  if (this != &other) {
    wipe();
    public_key_ = other.public_key_;
    secret_key_ = other.secret_key_;
    other.wipe();
  }
  return *this;
}

Ed25519Keypair::~Ed25519Keypair() { wipe(); }

void Ed25519Keypair::wipe() noexcept { sodium_memzero(secret_key_.data(), secret_key_.size()); }

auto Ed25519Keypair::public_key() const noexcept
    -> std::span<const std::uint8_t, ED25519_PUBLIC_KEY_BYTES> {
  return public_key_;
}

auto Ed25519Keypair::secret_key() const noexcept
    -> std::span<const std::uint8_t, ED25519_SECRET_KEY_BYTES> {
  return secret_key_;
}

auto pre_authentication_encoding(std::span<const std::string_view> pieces) -> std::string {
  std::size_t total = 8;
  for (const auto piece : pieces) {
    total += 8 + piece.size();
  }
  std::string out;
  out.reserve(total);
  append_le64(out, static_cast<std::uint64_t>(pieces.size()));
  for (const auto piece : pieces) {
    append_le64(out, static_cast<std::uint64_t>(piece.size()));
    out.append(piece);
  }
  return out;
}

auto paseto_v4_public_sign(std::span<const std::uint8_t> secret_key, std::string_view message,
                           std::string_view footer, std::string_view implicit_assertion)
    -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  if (secret_key.size() != ED25519_SECRET_KEY_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Ed25519 secret key must be exactly 64 bytes"));
  }
  const std::array<std::string_view, 4> pieces{
      PASETO_V4_PUBLIC_HEADER, message, footer, implicit_assertion};
  const auto m2 = pre_authentication_encoding(pieces);

  std::array<std::uint8_t, ED25519_SIGNATURE_BYTES> sig{};
  unsigned long long sig_len = 0;
  if (crypto_sign_ed25519_detached(sig.data(), &sig_len,
                                   reinterpret_cast<const unsigned char*>(m2.data()), m2.size(),
                                   secret_key.data()) != 0 ||
      sig_len != ED25519_SIGNATURE_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to sign PASETO v4.public"));
  }

  std::string body;
  body.reserve(message.size() + sig.size());
  body.append(message);
  body.append(reinterpret_cast<const char*>(sig.data()), sig.size());

  const auto body_b64 = encode_b64url(body);
  if (!body_b64) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to encode PASETO payload"));
  }

  std::string token{PASETO_V4_PUBLIC_HEADER};
  token.append(*body_b64);
  if (!footer.empty()) {
    const auto footer_b64 = encode_b64url(footer);
    if (!footer_b64) {
      return std::unexpected(Error::make(ErrorCode::internal, "failed to encode PASETO footer"));
    }
    token.push_back('.');
    token.append(*footer_b64);
  }
  return token;
}

auto paseto_v4_public_verify(std::span<const std::uint8_t> public_key, std::string_view token,
                             std::string_view implicit_assertion)
    -> Result<PasetoVerifiedPayload> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium failed to initialize"));
  }
  if (public_key.size() != ED25519_PUBLIC_KEY_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "Ed25519 public key must be exactly 32 bytes"));
  }
  if (token.size() > MAX_PASETO_TOKEN_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "PASETO v4.public token exceeds 16 KiB limit"));
  }
  if (!token.starts_with(PASETO_V4_PUBLIC_HEADER)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "token does not start with v4.public."));
  }

  const auto rest = token.substr(PASETO_V4_PUBLIC_HEADER.size());
  const auto dot = rest.find('.');
  std::string_view payload_b64 = rest;
  std::string footer;
  if (dot != std::string_view::npos) {
    payload_b64 = rest.substr(0, dot);
    const auto footer_b64 = rest.substr(dot + 1);
    if (footer_b64.empty() || footer_b64.find('.') != std::string_view::npos) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "malformed PASETO v4.public footer segment"));
    }
    const auto decoded_footer = decode_b64url(footer_b64);
    if (!decoded_footer) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "invalid base64url PASETO footer"));
    }
    footer = *decoded_footer;
  }

  const auto decoded_body = decode_b64url(payload_b64);
  if (!decoded_body || decoded_body->size() < ED25519_SIGNATURE_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "malformed or truncated PASETO payload"));
  }

  const auto msg_len = decoded_body->size() - ED25519_SIGNATURE_BYTES;
  const std::string_view message{decoded_body->data(), msg_len};
  const auto* sig_ptr = reinterpret_cast<const unsigned char*>(decoded_body->data() + msg_len);

  const std::array<std::string_view, 4> pieces{
      PASETO_V4_PUBLIC_HEADER, message, footer, implicit_assertion};
  const auto m2 = pre_authentication_encoding(pieces);

  if (crypto_sign_ed25519_verify_detached(sig_ptr,
                                          reinterpret_cast<const unsigned char*>(m2.data()),
                                          m2.size(), public_key.data()) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "PASETO v4.public signature verification failed"));
  }

  return PasetoVerifiedPayload{std::string{message}, std::move(footer)};
}

auto has_valid_step_up(const AssertionClaims& claims, std::int64_t now_epoch_seconds) noexcept
    -> bool {
  return claims.step_up_exp > now_epoch_seconds && claims.exp > now_epoch_seconds;
}

auto mint_assertion(const Ed25519Keypair& keypair, const AssertionClaims& claims,
                    std::string_view implicit_assertion) -> Result<std::string> {
  const auto valid = validate_claims_for_mint(claims);
  if (!valid) {
    return std::unexpected(valid.error());
  }
  const auto message = encode_claims_json(claims);
  const auto footer = encode_footer_json(claims.kid);
  return paseto_v4_public_sign(keypair.secret_key(), message, footer, implicit_assertion);
}

auto verify_assertion(std::span<const std::uint8_t> public_key, std::string_view token,
                      const VerifyAssertionOptions& options) -> Result<AssertionClaims> {
  if (options.expected_audience.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected_audience must be non-empty"));
  }
  if (options.expected_peer_san.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "expected_peer_san must be non-empty"));
  }
  if (options.max_clock_skew_seconds < 0 ||
      options.max_clock_skew_seconds > MAX_CLOCK_SKEW_SECONDS) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument, "max_clock_skew_seconds must be in [0, 5]"));
  }
  if (options.max_ttl_seconds <= 0 || options.max_ttl_seconds > MAX_ASSERTION_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "max_ttl_seconds must be in [1, 300]"));
  }

  auto verified = paseto_v4_public_verify(public_key, token, options.implicit_assertion);
  if (!verified) {
    return std::unexpected(verified.error());
  }
  if (verified->footer.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion token is missing required kid footer"));
  }

  StrictJsonParser footer_parser{verified->footer};
  auto footer_obj = footer_parser.parse_object();
  if (!footer_obj) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "malformed assertion footer JSON"));
  }
  if (footer_obj->size() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion footer must contain only kid"));
  }
  const auto footer_kid = get_string_claim(*footer_obj, "kid");
  if (!footer_kid) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, footer_kid.error().message));
  }

  StrictJsonParser claims_parser{verified->message};
  auto claims_obj = claims_parser.parse_object();
  if (!claims_obj) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "malformed assertion claims JSON"));
  }

  static const std::set<std::string_view> allowed_keys{
      "actor_kind", "aud", "auth_method", "caps", "exp", "iat", "iss", "jti", "kid", "peer_san",
      "step_up_exp", "sub"};
  for (const auto& [key, _] : *claims_obj) {
    if (!allowed_keys.contains(key)) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "unknown claim in assertion: " + key));
    }
  }

  std::int64_t step_up_exp = 0;
  if (const auto step_it = claims_obj->find("step_up_exp"); step_it != claims_obj->end()) {
    const auto* num = std::get_if<std::int64_t>(&step_it->second.data);
    if (num == nullptr || *num < 0) {
      return std::unexpected(Error::make(ErrorCode::permission_denied,
                                         "assertion step_up_exp must be a non-negative integer"));
    }
    step_up_exp = *num;
  }

  std::string auth_method;
  if (const auto method_it = claims_obj->find("auth_method"); method_it != claims_obj->end()) {
    const auto* str = std::get_if<std::string>(&method_it->second.data);
    if (str == nullptr || str->size() > MAX_AUTH_METHOD_BYTES) {
      return std::unexpected(Error::make(ErrorCode::permission_denied,
                                         "assertion auth_method must be a string <= 64 bytes"));
    }
    for (const char ch : *str) {
      const auto byte = static_cast<unsigned char>(ch);
      if (byte < 0x20U || byte == 0x7FU) {
        return std::unexpected(Error::make(ErrorCode::permission_denied,
                                           "assertion auth_method contains control characters"));
      }
    }
    auth_method = *str;
  }

  auto iss = get_string_claim(*claims_obj, "iss");
  auto aud = get_string_claim(*claims_obj, "aud");
  auto sub = get_string_claim(*claims_obj, "sub");
  auto actor_kind = get_string_claim(*claims_obj, "actor_kind");
  auto jti = get_string_claim(*claims_obj, "jti");
  auto peer_san = get_string_claim(*claims_obj, "peer_san");
  auto kid = get_string_claim(*claims_obj, "kid");
  auto iat = get_int64_claim(*claims_obj, "iat");
  auto exp = get_int64_claim(*claims_obj, "exp");
  if (!iss || !aud || !sub || !actor_kind || !jti || !peer_san || !kid || !iat || !exp) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion is missing or has invalid required claims"));
  }

  const auto caps_it = claims_obj->find("caps");
  if (caps_it == claims_obj->end()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "missing required claim: caps"));
  }
  const auto* caps_arr = std::get_if<JsonValue::Array>(&caps_it->second.data);
  if (caps_arr == nullptr) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "claim caps must be a string array"));
  }
  if (caps_arr->size() > MAX_ASSERTION_CAPS) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion caps count exceeds 128"));
  }
  std::vector<std::string> caps;
  caps.reserve(caps_arr->size());
  for (const auto& elem : *caps_arr) {
    const auto* cap_str = std::get_if<std::string>(&elem.data);
    if (cap_str == nullptr || cap_str->empty()) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "claim caps must contain non-empty strings"));
    }
    caps.push_back(*cap_str);
  }

  if (*kid != *footer_kid) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion kid claim does not match footer kid"));
  }
  if (*iat < 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion iat must be non-negative"));
  }
  if (*exp <= *iat) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion exp must be greater than iat"));
  }
  const auto max_ttl = std::min(options.max_ttl_seconds, MAX_ASSERTION_TTL_SECONDS);
  const auto ttl = static_cast<std::uint64_t>(*exp) - static_cast<std::uint64_t>(*iat);
  if (ttl > static_cast<std::uint64_t>(max_ttl)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion TTL exceeds policy maximum"));
  }
  const auto skew = options.max_clock_skew_seconds;
  const auto min_valid_now = *iat < std::numeric_limits<std::int64_t>::min() + skew
                                 ? std::numeric_limits<std::int64_t>::min()
                                 : *iat - skew;
  if (options.now_epoch_seconds < min_valid_now) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion is not yet valid"));
  }
  const auto now_minus_skew =
      options.now_epoch_seconds < std::numeric_limits<std::int64_t>::min() + skew
          ? std::numeric_limits<std::int64_t>::min()
          : options.now_epoch_seconds - skew;
  if (now_minus_skew >= *exp) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "assertion has expired"));
  }
  if (*aud != options.expected_audience) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion audience mismatch"));
  }
  if (*peer_san != options.expected_peer_san) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion peer_san mismatch"));
  }
  if (!options.expected_issuer.empty() && *iss != options.expected_issuer) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion issuer mismatch"));
  }

  AssertionClaims parsed{
      .iss = std::move(*iss),
      .aud = std::move(*aud),
      .sub = std::move(*sub),
      .actor_kind = std::move(*actor_kind),
      .caps = std::move(caps),
      .iat = *iat,
      .exp = *exp,
      .jti = std::move(*jti),
      .peer_san = std::move(*peer_san),
      .kid = std::move(*kid),
      .step_up_exp = step_up_exp,
      .auth_method = std::move(auth_method),
  };
  if (options.require_step_up && !has_valid_step_up(parsed, options.now_epoch_seconds)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "assertion lacks live step_up_exp elevation"));
  }
  return parsed;
}

}  // namespace cms::crypto
