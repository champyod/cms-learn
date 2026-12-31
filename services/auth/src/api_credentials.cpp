#include <cms/auth/api_credentials.hpp>

#include <cms/auth/actor_kind.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <sodium.h>

namespace cms::auth {
namespace {

constexpr int BASE64_VARIANT = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
constexpr std::size_t PAT_PREFIX_RAND_LEN = 8;
constexpr std::size_t PAT_SECRET_RAND_BYTES = 24;
constexpr std::size_t PAT_CRC_HEX_LEN = 8;
constexpr std::size_t TOKEN_HASH_BYTES = 32;
constexpr std::size_t MAX_JWT_BYTES = 8192;
constexpr std::array<char, 16> HEX_DIGITS{'0', '1', '2', '3', '4', '5', '6', '7',
                                          '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
constexpr std::string_view ALNUM_CHARS =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

auto ensure_sodium() -> bool { return sodium_init() >= 0; }

template <typename T>
auto as_bytes(std::span<const T> input) -> std::span<const std::byte> {
  return std::as_bytes(input);
}

auto sha256_string(std::string_view text) -> std::array<std::uint8_t, TOKEN_HASH_BYTES> {
  std::array<std::uint8_t, TOKEN_HASH_BYTES> digest{};
  crypto_hash_sha256(digest.data(),
                     text.empty() ? nullptr : reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  return digest;
}

auto is_b64url_char(char ch) noexcept -> bool {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
         ch == '-' || ch == '_';
}

auto is_alnum_ascii(char ch) noexcept -> bool {
  return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

auto is_lower_hex(char ch) noexcept -> bool {
  return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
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
  if (encoded.empty() || encoded.size() % 4 == 1) {
    return std::nullopt;
  }
  for (const char ch : encoded) {
    if (!is_b64url_char(ch)) {
      return std::nullopt;
    }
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

auto random_b64url_bytes(std::size_t num_bytes) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::string raw(num_bytes, '\0');
  randombytes_buf(raw.data(), raw.size());
  auto encoded = encode_b64url(raw);
  sodium_memzero(raw.data(), raw.size());
  if (!encoded) {
    return std::unexpected(Error::make(ErrorCode::internal, "base64url encoding failed"));
  }
  return *encoded;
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
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                 (ch >= 'A' && ch <= 'F'))) {
      return false;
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

auto is_blank(std::string_view text) noexcept -> bool {
  return std::all_of(text.begin(), text.end(),
                     [](unsigned char ch) { return std::isspace(ch) != 0; });
}

auto parse_pg_text_array(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  if (text.size() < 2 || text.front() != '{' || text.back() != '}') {
    return out;
  }
  const std::string_view inner = text.substr(1, text.size() - 2);
  if (inner.empty()) {
    return out;
  }
  std::size_t pos = 0;
  while (pos < inner.size()) {
    std::string item;
    if (inner[pos] == '"') {
      ++pos;
      while (pos < inner.size()) {
        const char ch = inner[pos++];
        if (ch == '\\' && pos < inner.size()) {
          item.push_back(inner[pos++]);
        } else if (ch == '"') {
          break;
        } else {
          item.push_back(ch);
        }
      }
      if (pos < inner.size() && inner[pos] == ',') {
        ++pos;
      }
    } else {
      const auto comma = inner.find(',', pos);
      if (comma == std::string_view::npos) {
        item.assign(inner.substr(pos));
        pos = inner.size();
      } else {
        item.assign(inner.substr(pos, comma - pos));
        pos = comma + 1;
      }
    }
    if (!item.empty()) {
      out.push_back(std::move(item));
    }
  }
  return out;
}

auto format_pg_text_array(std::span<const std::string> values) -> std::string {
  std::string out = "{";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.push_back('"');
    for (const char ch : values[i]) {
      if (ch == '"' || ch == '\\') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    out.push_back('"');
  }
  out.push_back('}');
  return out;
}

auto mask_to_scope_string(authz::CapabilityMask mask) -> std::string {
  std::string out;
  for (const auto& entry : authz::CAPABILITY_TABLE) {
    if (mask.has(entry.capability)) {
      if (!out.empty()) {
        out.push_back(' ');
      }
      out.append(entry.name);
    }
  }
  return out;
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
          out.append("\\u00");
          out.push_back(HEX_DIGITS[(static_cast<unsigned>(byte) >> 4U) & 0x0FU]);
          out.push_back(HEX_DIGITS[byte & 0x0FU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

struct JsonValue {
  std::variant<std::monostate, std::string, std::int64_t> data;
};

class StrictJwtJsonParser {
 public:
  explicit StrictJwtJsonParser(std::string_view input) : input_(input) {}

  [[nodiscard]] auto parse_object() -> Result<std::map<std::string, JsonValue, std::less<>>> {
    skip_ws();
    if (!consume('{')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON object"));
    }
    std::map<std::string, JsonValue, std::less<>> obj;
    skip_ws();
    if (consume('}')) {
      skip_ws();
      if (pos_ != input_.size()) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "trailing JSON bytes"));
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
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "duplicate JSON key"));
      }
      skip_ws();
      if (!consume(':')) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected ':' in JSON"));
      }
      skip_ws();
      JsonValue val;
      if (pos_ < input_.size() && input_[pos_] == '"') {
        auto str = parse_string();
        if (!str) {
          return std::unexpected(str.error());
        }
        val.data = std::move(*str);
      } else if (pos_ < input_.size() &&
                 ((input_[pos_] >= '0' && input_[pos_] <= '9') || input_[pos_] == '-')) {
        auto num = parse_int();
        if (!num) {
          return std::unexpected(num.error());
        }
        val.data = *num;
      } else {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "unsupported JSON value type in JWT"));
      }
      obj.emplace(std::move(*key), std::move(val));
      skip_ws();
      if (consume(',')) {
        continue;
      }
      if (consume('}')) {
        break;
      }
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "expected ',' or '}' in JSON"));
    }
    skip_ws();
    if (pos_ != input_.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "trailing JSON bytes"));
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

  [[nodiscard]] auto parse_string() -> Result<std::string> {
    if (!consume('"')) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "expected JSON string"));
    }
    std::string out;
    while (pos_ < input_.size()) {
      const char ch = input_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (static_cast<unsigned char>(ch) < 0x20U) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "control char in JSON string"));
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= input_.size()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "truncated JSON string escape"));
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
        default:
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument, "unsupported escape in JWT JSON"));
      }
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "unterminated JSON string"));
  }

  [[nodiscard]] auto parse_int() -> Result<std::int64_t> {
    const std::size_t start = pos_;
    if (input_[pos_] == '-') {
      ++pos_;
    }
    while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
      ++pos_;
    }
    std::int64_t value = 0;
    const auto slice = input_.substr(start, pos_ - start);
    const auto [ptr, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), value);
    if (ec != std::errc{} || ptr != slice.data() + slice.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid integer in JWT"));
    }
    return value;
  }

  std::string_view input_;
  std::size_t pos_{0};
};

auto unseal_signing_key_row(const db::PgResult& res, const crypto::EnvelopeSealer& sealer)
    -> Result<UnsealedSigningKey> {
  const std::string kid(res.text(0, 0));
  const std::string public_jwk(res.text(0, 1));
  const std::string master_key_id(res.text(0, 2));
  auto key_version_res = parse_int64_field(res.text(0, 3));
  if (!key_version_res || *key_version_res <= 0) {
    return std::unexpected(Error::make(ErrorCode::internal, "invalid signing_keys key_version"));
  }
  const auto key_version = static_cast<std::uint64_t>(*key_version_res);
  const std::string secret_key = "signing_key:" + kid;
  auto expected_aad = crypto::canonical_aad(secret_key, key_version, master_key_id);
  const std::string stored_aad(res.text(0, 8));
  if (!expected_aad || stored_aad != *expected_aad) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "signing_key AAD mismatch"));
  }

  auto wrapped_dek = res.bytea(0, 4);
  auto dek_nonce = res.bytea(0, 5);
  auto sealed_priv = res.bytea(0, 6);
  auto value_nonce = res.bytea(0, 7);
  if (!wrapped_dek || !dek_nonce || !sealed_priv || !value_nonce ||
      wrapped_dek->size() != crypto::WRAPPED_DEK_BYTES ||
      dek_nonce->size() != crypto::NONCE_BYTES || value_nonce->size() != crypto::NONCE_BYTES) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt signing_key envelope"));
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
  record.ciphertext.resize(sealed_priv->size());
  std::transform(sealed_priv->begin(), sealed_priv->end(), record.ciphertext.begin(),
                 [](std::byte byte) { return static_cast<std::uint8_t>(byte); });

  auto opened = sealer.open(record);
  if (!opened) {
    return std::unexpected(opened.error());
  }
  auto keypair = crypto::Ed25519Keypair::from_secret_key(*opened);
  sodium_memzero(opened->data(), opened->size());
  if (!keypair) {
    return std::unexpected(keypair.error());
  }
  StrictJwtJsonParser jwk_parser(public_jwk);
  auto jwk_object = jwk_parser.parse_object();
  if (!jwk_object) {
    return std::unexpected(Error::make(ErrorCode::internal, "signing_key public_jwk is not JSON"));
  }
  const auto x_it = jwk_object->find("x");
  if (x_it == jwk_object->end()) {
    return std::unexpected(Error::make(ErrorCode::internal, "signing_key public_jwk lacks x"));
  }
  const auto* stored_x = std::get_if<std::string>(&x_it->second.data);
  if (stored_x == nullptr) {
    return std::unexpected(Error::make(ErrorCode::internal, "signing_key public_jwk x is not text"));
  }
  auto stored_public = decode_b64url(*stored_x);
  if (!stored_public || stored_public->size() != crypto::ED25519_PUBLIC_KEY_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::internal, "signing_key public_jwk x is malformed"));
  }
  if (sodium_memcmp(stored_public->data(), keypair->public_key().data(),
                    crypto::ED25519_PUBLIC_KEY_BYTES) != 0) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "signing_key public_jwk does not match its sealed private key"));
  }
  return UnsealedSigningKey{kid, public_jwk, std::move(*keypair)};
}

auto is_valid_pkce_verifier(std::string_view verifier) noexcept -> bool {
  if (verifier.size() < MIN_PKCE_VERIFIER_LENGTH || verifier.size() > MAX_PKCE_VERIFIER_LENGTH) {
    return false;
  }
  for (const char ch : verifier) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_' || ch == '~';
    if (!ok) {
      return false;
    }
  }
  return true;
}

auto mask_to_scope_names(authz::CapabilityMask mask) -> std::vector<std::string> {
  std::vector<std::string> out;
  for (const auto& entry : authz::CAPABILITY_TABLE) {
    if (mask.has(entry.capability)) {
      out.emplace_back(entry.name);
    }
  }
  return out;
}

auto is_valid_s256_challenge(std::string_view challenge) noexcept -> bool {
  if (challenge.size() != 43) {
    return false;
  }
  for (const char ch : challenge) {
    if (!is_b64url_char(ch)) {
      return false;
    }
  }
  return true;
}

auto issue_tokens_for_scopes(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                             std::string_view client_id, std::string_view principal_id,
                             std::string_view family_id, std::span<const std::string> scope_names,
                             std::string_view issuer, std::string_view audience,
                             std::int64_t access_ttl_seconds, std::int64_t refresh_ttl_seconds)
    -> Result<OAuthExchangeResult> {
  if (access_ttl_seconds <= 0 || access_ttl_seconds > 86400LL || refresh_ttl_seconds <= 0 ||
      refresh_ttl_seconds > MAX_PAT_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "OAuth token TTLs out of allowed bounds"));
  }
  constexpr std::string_view p_sql =
      "SELECT status, capabilities::text, EXTRACT(EPOCH FROM now())::bigint::text"
      " FROM principals WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> p_params{db::PgParam::text(principal_id)};
  auto p_res = tx.exec_params(p_sql, p_params);
  if (!p_res) {
    return std::unexpected(p_res.error());
  }
  if (p_res->row_count() != 1 || p_res->text(0, 0) != "active") {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "principal is not active"));
  }
  const auto live_cap_names = parse_pg_text_array(p_res->text(0, 1));
  auto live_caps = authz::parse_capability_mask(live_cap_names);
  auto requested_caps = authz::parse_capability_mask(scope_names);
  auto now_epoch = parse_int64_field(p_res->text(0, 2));
  if (!live_caps || !requested_caps || !now_epoch || *now_epoch < 0 ||
      *now_epoch > std::numeric_limits<std::int64_t>::max() - access_ttl_seconds) {
    return std::unexpected(Error::make(ErrorCode::internal, "failed to resolve OAuth capabilities"));
  }
  const auto effective = authz::effective_capabilities(*live_caps, *requested_caps);
  const auto effective_names = mask_to_scope_names(effective);
  if (effective_names.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "principal holds none of the requested scopes"));
  }
  const std::string scope_str = mask_to_scope_string(effective);

  auto signing_key = load_active_signing_key(tx, sealer);
  if (!signing_key) {
    return std::unexpected(signing_key.error());
  }
  auto jti = generate_uuid_v7();
  if (!jti) {
    return std::unexpected(jti.error());
  }
  const OAuthJwtClaims jwt_claims{
      std::string(issuer),
      std::string(audience),
      std::string(principal_id),
      *jti,
      std::string(client_id),
      scope_str,
      *now_epoch,
      *now_epoch + access_ttl_seconds,
  };
  auto access_token = issue_eddsa_jwt(signing_key->keypair, signing_key->kid, jwt_claims);
  if (!access_token) {
    return std::unexpected(access_token.error());
  }

  auto refresh_id = generate_uuid_v7();
  auto refresh_plain = random_b64url_bytes(32);
  if (!refresh_id || !refresh_plain) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "refresh token generation failed"));
  }
  const auto refresh_hash = sha256_string(*refresh_plain);

  constexpr std::string_view ins_refresh_sql =
      "INSERT INTO oauth_refresh_tokens ("
      "  id, principal_id, client_id, family_id, token_hash, scopes, expires_at"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3, $4::uuid, $5::bytea, $6::text[],"
      "  now() + make_interval(secs => $7::double precision)"
      ")";
  const std::array<db::PgParam, 7> ins_params{
      db::PgParam::text(*refresh_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(client_id),
      db::PgParam::text(family_id),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(refresh_hash))),
      db::PgParam::text(format_pg_text_array(effective_names)),
      db::PgParam::int64(refresh_ttl_seconds),
  };
  auto ins_res = tx.exec_params(ins_refresh_sql, ins_params);
  if (!ins_res) {
    sodium_memzero(refresh_plain->data(), refresh_plain->size());
    return std::unexpected(ins_res.error());
  }

  OAuthExchangeResult out;
  out.ok = true;
  out.access_token = std::move(*access_token);
  out.refresh_token = std::move(*refresh_plain);
  out.token_type = "Bearer";
  out.expires_in_seconds = access_ttl_seconds;
  out.scope = scope_str;
  return out;
}

}  // namespace

auto compute_crc32_hex(std::string_view data) -> std::string {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const char ch : data) {
    crc ^= static_cast<std::uint32_t>(static_cast<unsigned char>(ch));
    for (int bit = 0; bit < 8; ++bit) {
      if ((crc & 1U) != 0U) {
        crc = (crc >> 1U) ^ 0xEDB88320U;
      } else {
        crc >>= 1U;
      }
    }
  }
  crc = ~crc;
  std::string hex(PAT_CRC_HEX_LEN, '0');
  for (std::size_t i = PAT_CRC_HEX_LEN; i > 0; --i) {
    hex[i - 1] = HEX_DIGITS[crc & 0x0FU];
    crc >>= 4U;
  }
  return hex;
}

auto verify_pat_format_and_checksum(std::string_view token) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  constexpr std::string_view head = "cmsl_pat_";
  if (!token.starts_with(head)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid PAT prefix"));
  }
  const std::size_t sep = token.find('_', head.size());
  if (sep == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "missing PAT separator"));
  }
  const std::string_view prefix = token.substr(0, sep);
  const std::size_t rand_len = sep - head.size();
  if (rand_len < 6 || rand_len > 12) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "PAT prefix identifier out of bounds"));
  }
  for (std::size_t i = head.size(); i < sep; ++i) {
    if (!is_alnum_ascii(token[i])) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "PAT prefix identifier must be alphanumeric"));
    }
  }
  const std::size_t body_start = sep + 1;
  if (token.size() < body_start + 32 + PAT_CRC_HEX_LEN) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "PAT secret too short"));
  }
  const std::string_view payload = token.substr(0, token.size() - PAT_CRC_HEX_LEN);
  const std::string_view crc_suffix = token.substr(token.size() - PAT_CRC_HEX_LEN);
  for (const char ch : crc_suffix) {
    if (!is_lower_hex(ch)) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "PAT CRC32 suffix malformed"));
    }
  }
  const std::string expected_crc = compute_crc32_hex(payload);
  if (sodium_memcmp(expected_crc.data(), crc_suffix.data(), PAT_CRC_HEX_LEN) != 0) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "PAT CRC32 mismatch"));
  }
  return std::string(prefix);
}

auto create_pat(db::PgTransaction& tx, std::string_view principal_id, std::string_view label,
                std::span<const std::string> scopes, std::int64_t ttl_seconds)
    -> Result<IssuedPat> {
  if (!is_valid_uuid_text(principal_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (label.empty() || is_blank(label)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "PAT label must be non-empty"));
  }
  if (scopes.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "PAT scopes must be non-empty"));
  }
  if (ttl_seconds <= 0 || ttl_seconds > MAX_PAT_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "PAT ttl_seconds must be in (0, 366 days]"));
  }
  auto parsed_scopes = authz::parse_capability_mask(scopes);
  if (!parsed_scopes || parsed_scopes->is_empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "PAT contains invalid capability scope"));
  }

  constexpr std::string_view p_sql =
      "SELECT status, capabilities::text FROM principals WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> p_params{db::PgParam::text(principal_id)};
  auto p_res = tx.exec_params(p_sql, p_params);
  if (!p_res) {
    return std::unexpected(p_res.error());
  }
  if (p_res->row_count() != 1 || p_res->text(0, 0) != "active") {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "principal is not active"));
  }
  const auto live_cap_names = parse_pg_text_array(p_res->text(0, 1));
  auto live_caps = authz::parse_capability_mask(live_cap_names);
  if (!live_caps) {
    return std::unexpected(live_caps.error());
  }
  if (authz::effective_capabilities(*live_caps, *parsed_scopes) != *parsed_scopes) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied, "PAT scopes must be a subset of live principal capabilities"));
  }

  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  std::string prefix = "cmsl_pat_";
  for (std::size_t i = 0; i < PAT_PREFIX_RAND_LEN; ++i) {
    const auto idx = randombytes_uniform(static_cast<std::uint32_t>(ALNUM_CHARS.size()));
    prefix.push_back(ALNUM_CHARS[idx]);
  }
  auto secret = random_b64url_bytes(PAT_SECRET_RAND_BYTES);
  if (!secret) {
    return std::unexpected(secret.error());
  }
  std::string body = prefix + "_" + *secret;
  sodium_memzero(secret->data(), secret->size());
  const std::string crc = compute_crc32_hex(body);
  std::string plaintext = body + crc;
  sodium_memzero(body.data(), body.size());
  const auto token_hash = sha256_string(plaintext);
  auto token_id = generate_uuid_v7();
  if (!token_id) {
    sodium_memzero(plaintext.data(), plaintext.size());
    return std::unexpected(token_id.error());
  }

  constexpr std::string_view sql =
      "INSERT INTO personal_access_tokens ("
      "  id, principal_id, label, token_prefix, token_hash, scopes, expires_at"
      ") VALUES ("
      "  $1::uuid, $2::uuid, $3, $4, $5::bytea, $6::text[],"
      "  now() + make_interval(secs => $7::double precision)"
      ") RETURNING EXTRACT(EPOCH FROM expires_at)::bigint::text";
  const std::array<db::PgParam, 7> params{
      db::PgParam::text(*token_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(label),
      db::PgParam::text(prefix),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
      db::PgParam::text(format_pg_text_array(scopes)),
      db::PgParam::int64(ttl_seconds),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    sodium_memzero(plaintext.data(), plaintext.size());
    return std::unexpected(res.error());
  }
  auto expires_epoch = parse_int64_field(res->text(0, 0));
  if (!expires_epoch) {
    sodium_memzero(plaintext.data(), plaintext.size());
    return std::unexpected(expires_epoch.error());
  }
  return IssuedPat{std::move(*token_id), std::move(plaintext), std::move(prefix), *expires_epoch};
}

auto introspect_pat(db::PgTransaction& tx, std::string_view bearer_token)
    -> Result<ApiCredentialIntrospection> {
  ApiCredentialIntrospection out;
  auto prefix_ok = verify_pat_format_and_checksum(bearer_token);
  if (!prefix_ok) {
    out.failure_reason = "invalid_pat_format_or_checksum";
    return out;
  }
  const auto token_hash = sha256_string(bearer_token);
  constexpr std::string_view sql =
      "SELECT t.id::text, t.principal_id::text, t.scopes::text,"
      "       EXTRACT(EPOCH FROM t.expires_at)::bigint::text,"
      "       (t.revoked_at IS NOT NULL)::text,"
      "       (t.expires_at <= now())::text,"
      "       p.kind, p.status, p.capabilities::text"
      " FROM personal_access_tokens t"
      " JOIN principals p ON p.id = t.principal_id"
      " WHERE t.token_hash = $1::bytea";
  const std::array<db::PgParam, 1> params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    out.failure_reason = "pat_not_found";
    return out;
  }
  if (res->text(0, 4) == "t" || res->text(0, 4) == "true") {
    out.failure_reason = "pat_revoked";
    return out;
  }
  if (res->text(0, 5) == "t" || res->text(0, 5) == "true") {
    out.failure_reason = "pat_expired";
    return out;
  }
  if (res->text(0, 7) != "active") {
    out.failure_reason = "principal_inactive";
    return out;
  }
  const auto token_scope_names = parse_pg_text_array(res->text(0, 2));
  const auto live_cap_names = parse_pg_text_array(res->text(0, 8));
  auto token_scopes = authz::parse_capability_mask(token_scope_names);
  auto live_caps = authz::parse_capability_mask(live_cap_names);
  const auto actor_kind = actor_kind_for_principal(res->text(0, 6));
  auto expires_epoch = parse_int64_field(res->text(0, 3));
  if (!token_scopes || !live_caps || actor_kind == authz::ActorKind::unspecified ||
      !expires_epoch) {
    return std::unexpected(Error::make(ErrorCode::internal, "corrupt PAT or principal metadata"));
  }

  constexpr std::string_view touch_sql =
      "UPDATE personal_access_tokens SET last_used_at = now()"
      " WHERE id = $1::uuid AND (last_used_at IS NULL OR last_used_at < now() - interval '1 minute')";
  const std::array<db::PgParam, 1> touch_params{db::PgParam::text(res->text(0, 0))};
  auto touch_res = tx.exec_params(touch_sql, touch_params);
  if (!touch_res) {
    return std::unexpected(touch_res.error());
  }

  out.active = true;
  out.token_id = std::string(res->text(0, 0));
  out.principal_id = std::string(res->text(0, 1));
  out.actor_kind = actor_kind;
  out.effective_caps = authz::effective_capabilities(*live_caps, *token_scopes);
  out.expires_at_epoch = *expires_epoch;
  return out;
}

auto revoke_pat(db::PgTransaction& tx, std::string_view token_id,
                std::optional<std::string_view> principal_id_filter) -> Result<bool> {
  if (!is_valid_uuid_text(token_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid token_id UUID"));
  }
  if (principal_id_filter) {
    if (!is_valid_uuid_text(*principal_id_filter)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
    }
    constexpr std::string_view sql =
        "UPDATE personal_access_tokens SET revoked_at = now()"
        " WHERE id = $1::uuid AND principal_id = $2::uuid AND revoked_at IS NULL";
    const std::array<db::PgParam, 2> params{
        db::PgParam::text(token_id),
        db::PgParam::text(*principal_id_filter),
    };
    auto res = tx.exec_params(sql, params);
    if (!res) {
      return std::unexpected(res.error());
    }
    return res->affected_rows() == 1;
  }

  constexpr std::string_view sql =
      "UPDATE personal_access_tokens SET revoked_at = now()"
      " WHERE id = $1::uuid AND revoked_at IS NULL";
  const std::array<db::PgParam, 1> params{db::PgParam::text(token_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return res->affected_rows() == 1;
}

auto compute_pkce_s256_challenge(std::string_view code_verifier) -> Result<std::string> {
  if (!is_valid_pkce_verifier(code_verifier)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "PKCE code_verifier must be 43..128 unreserved chars"));
  }
  const auto digest = sha256_string(code_verifier);
  const std::string_view digest_view(reinterpret_cast<const char*>(digest.data()), digest.size());
  auto encoded = encode_b64url(digest_view);
  if (!encoded) {
    return std::unexpected(Error::make(ErrorCode::internal, "PKCE base64url encoding failed"));
  }
  return *encoded;
}

auto verify_pkce_s256(std::string_view code_verifier, std::string_view expected_challenge,
                      std::string_view code_challenge_method) -> Result<void> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (code_challenge_method != "S256") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only PKCE S256 method is accepted"));
  }
  if (!is_valid_s256_challenge(expected_challenge)) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "stored PKCE challenge malformed"));
  }
  auto computed = compute_pkce_s256_challenge(code_verifier);
  if (!computed) {
    return std::unexpected(computed.error());
  }
  if (computed->size() != expected_challenge.size() ||
      sodium_memcmp(computed->data(), expected_challenge.data(), expected_challenge.size()) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "PKCE S256 challenge mismatch"));
  }
  return {};
}

namespace {

struct NewSigningKey {
  std::string kid;
  std::string public_jwk;
  std::string master_key_id;
  std::uint64_t key_version{0};
  std::string aad_text;
  crypto::EnvelopeRecord sealed;
};

auto build_new_signing_key(const crypto::EnvelopeSealer& sealer, std::string_view kid,
                           std::uint64_t key_version) -> Result<NewSigningKey> {
  if (kid.empty() || key_version == 0 ||
      key_version > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) ||
      kid.find('|') != std::string_view::npos || kid.find('\0') != std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid signing key kid or version"));
  }
  auto keypair = crypto::Ed25519Keypair::generate();
  if (!keypair) {
    return std::unexpected(keypair.error());
  }
  const std::string_view pub_view(reinterpret_cast<const char*>(keypair->public_key().data()),
                                  keypair->public_key().size());
  auto x_b64 = encode_b64url(pub_view);
  if (!x_b64) {
    return std::unexpected(Error::make(ErrorCode::internal, "JWK base64url encoding failed"));
  }
  std::string jwk = "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"alg\":\"EdDSA\",\"use\":\"sig\",\"kid\":";
  append_json_string(jwk, kid);
  jwk.append(",\"x\":");
  append_json_string(jwk, *x_b64);
  jwk.push_back('}');

  const std::string secret_key = "signing_key:" + std::string(kid);
  auto sealed = sealer.seal(secret_key, key_version, keypair->secret_key());
  if (!sealed) {
    return std::unexpected(sealed.error());
  }
  auto aad = crypto::canonical_aad(secret_key, key_version, sealed->master_key_id);
  if (!aad) {
    return std::unexpected(aad.error());
  }
  return NewSigningKey{std::string(kid), std::move(jwk), sealed->master_key_id, key_version,
                       std::move(*aad), std::move(*sealed)};
}

auto insert_signing_key_row(db::PgTransaction& tx, const NewSigningKey& key, bool skip_existing)
    -> Result<std::int64_t> {
  constexpr std::string_view insert_sql =
      "INSERT INTO signing_keys ("
      "  kid, algorithm, public_jwk, master_key_id, key_version, cipher_algorithm,"
      "  wrapped_dek, dek_nonce, private_key_sealed, value_nonce, aad_text, active"
      ") VALUES ("
      "  $1, 'EdDSA', $2::jsonb, $3, $4::int, 'XChaCha20-Poly1305',"
      "  $5::bytea, $6::bytea, $7::bytea, $8::bytea, $9, true"
      ")";
  const std::string sql =
      skip_existing ? std::string(insert_sql) + " ON CONFLICT (kid) DO NOTHING"
                    : std::string(insert_sql);
  const std::array<db::PgParam, 9> params{
      db::PgParam::text(key.kid),
      db::PgParam::text(key.public_jwk),
      db::PgParam::text(key.master_key_id),
      db::PgParam::int32(static_cast<std::int32_t>(key.key_version)),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(key.sealed.wrapped_dek))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(key.sealed.dek_nonce))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(key.sealed.ciphertext))),
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(key.sealed.value_nonce))),
      db::PgParam::text(key.aad_text),
  };
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  return res->affected_rows();
}

}  // namespace

auto create_signing_key(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                        std::string_view kid, std::uint64_t key_version)
    -> Result<std::pair<std::string, std::string>> {
  auto built = build_new_signing_key(sealer, kid, key_version);
  if (!built) {
    return std::unexpected(built.error());
  }
  auto inserted = insert_signing_key_row(tx, *built, false);
  if (!inserted) {
    return std::unexpected(inserted.error());
  }
  return std::pair<std::string, std::string>{std::move(built->kid),
                                             std::move(built->public_jwk)};
}

auto create_signing_key_if_absent(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                  std::string_view kid, std::uint64_t key_version)
    -> Result<SigningKeyInsert> {
  auto built = build_new_signing_key(sealer, kid, key_version);
  if (!built) {
    return std::unexpected(built.error());
  }
  auto inserted = insert_signing_key_row(tx, *built, true);
  if (!inserted) {
    return std::unexpected(inserted.error());
  }
  if (*inserted == 1) {
    return SigningKeyInsert{true, std::move(built->kid), std::move(built->public_jwk)};
  }
  auto stored = load_signing_key_by_kid(tx, sealer, kid);
  if (!stored) {
    return std::unexpected(Error::make(
        stored.error().code,
        "signing key kid exists but its stored key is unusable: " + stored.error().message));
  }
  return SigningKeyInsert{false, std::move(stored->kid), std::move(stored->public_jwk_json)};
}

auto load_active_signing_key(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer)
    -> Result<UnsealedSigningKey> {
  constexpr std::string_view sql =
      "SELECT kid, public_jwk::text, master_key_id, key_version::text,"
      "       wrapped_dek, dek_nonce, private_key_sealed, value_nonce, aad_text"
      " FROM signing_keys"
      " WHERE active = true"
      " ORDER BY created_at DESC, kid DESC"
      " LIMIT 1";
  auto res = tx.exec_params(sql, {});
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "no active signing key found"));
  }
  return unseal_signing_key_row(*res, sealer);
}

auto load_signing_key_by_kid(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                             std::string_view kid) -> Result<UnsealedSigningKey> {
  if (kid.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "kid must be non-empty"));
  }
  constexpr std::string_view sql =
      "SELECT kid, public_jwk::text, master_key_id, key_version::text,"
      "       wrapped_dek, dek_nonce, private_key_sealed, value_nonce, aad_text"
      " FROM signing_keys"
      " WHERE kid = $1";
  const std::array<db::PgParam, 1> params{db::PgParam::text(kid)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "signing key kid not found"));
  }
  return unseal_signing_key_row(*res, sealer);
}

auto export_jwks(db::PgTransaction& tx) -> Result<JwksDocument> {
  constexpr std::string_view sql =
      "SELECT kid, public_jwk::text FROM signing_keys"
      " WHERE active = true"
      " ORDER BY created_at DESC, kid DESC";
  auto res = tx.exec_params(sql, {});
  if (!res) {
    return std::unexpected(res.error());
  }
  JwksDocument doc;
  std::ostringstream out;
  out << "{\"keys\":[";
  for (int row = 0; row < res->row_count(); ++row) {
    if (row == 0) {
      doc.active_kid = std::string(res->text(row, 0));
    } else {
      out << ',';
    }
    out << res->text(row, 1);
  }
  out << "]}";
  doc.jwks_json = out.str();
  return doc;
}

auto issue_eddsa_jwt(const crypto::Ed25519Keypair& keypair, std::string_view kid,
                     const OAuthJwtClaims& claims) -> Result<std::string> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (kid.empty() || claims.iss.empty() || claims.aud.empty() || claims.sub.empty() ||
      claims.jti.empty() || claims.exp <= claims.iat) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid EdDSA JWT header or claims"));
  }
  std::string header = "{\"alg\":\"EdDSA\",\"typ\":\"JWT\",\"kid\":";
  append_json_string(header, kid);
  header.push_back('}');

  std::string payload = "{\"iss\":";
  append_json_string(payload, claims.iss);
  payload.append(",\"aud\":");
  append_json_string(payload, claims.aud);
  payload.append(",\"sub\":");
  append_json_string(payload, claims.sub);
  payload.append(",\"jti\":");
  append_json_string(payload, claims.jti);
  payload.append(",\"client_id\":");
  append_json_string(payload, claims.client_id);
  payload.append(",\"scope\":");
  append_json_string(payload, claims.scope);
  payload.append(",\"iat\":");
  payload.append(std::to_string(claims.iat));
  payload.append(",\"exp\":");
  payload.append(std::to_string(claims.exp));
  payload.push_back('}');

  auto h_b64 = encode_b64url(header);
  auto p_b64 = encode_b64url(payload);
  if (!h_b64 || !p_b64) {
    return std::unexpected(Error::make(ErrorCode::internal, "JWT base64url encoding failed"));
  }
  const std::string signing_input = *h_b64 + "." + *p_b64;
  std::array<std::uint8_t, crypto_sign_ed25519_BYTES> sig{};
  crypto_sign_ed25519_detached(sig.data(), nullptr,
                               reinterpret_cast<const unsigned char*>(signing_input.data()),
                               signing_input.size(), keypair.secret_key().data());
  const std::string_view sig_view(reinterpret_cast<const char*>(sig.data()), sig.size());
  auto s_b64 = encode_b64url(sig_view);
  if (!s_b64) {
    return std::unexpected(Error::make(ErrorCode::internal, "JWT signature encoding failed"));
  }
  return signing_input + "." + *s_b64;
}

auto verify_eddsa_jwt(std::span<const std::uint8_t> public_key, std::string_view expected_kid,
                      std::string_view token, std::int64_t now_epoch_seconds,
                      std::string_view expected_issuer, std::string_view expected_audience)
    -> Result<OAuthJwtClaims> {
  if (!ensure_sodium()) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "libsodium initialization failed"));
  }
  if (public_key.size() != crypto::ED25519_PUBLIC_KEY_BYTES || token.empty() ||
      token.size() > MAX_JWT_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid JWT token or public key"));
  }
  const std::size_t dot1 = token.find('.');
  if (dot1 == std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "malformed JWT segments"));
  }
  const std::size_t dot2 = token.find('.', dot1 + 1);
  if (dot2 == std::string_view::npos || token.find('.', dot2 + 1) != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "malformed JWT segments"));
  }

  const std::string_view signing_input = token.substr(0, dot2);
  auto header_json = decode_b64url(token.substr(0, dot1));
  auto payload_json = decode_b64url(token.substr(dot1 + 1, dot2 - dot1 - 1));
  auto sig_bytes = decode_b64url(token.substr(dot2 + 1));
  if (!header_json || !payload_json || !sig_bytes ||
      sig_bytes->size() != crypto_sign_ed25519_BYTES) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid JWT encoding"));
  }
  if (crypto_sign_ed25519_verify_detached(
          reinterpret_cast<const unsigned char*>(sig_bytes->data()),
          reinterpret_cast<const unsigned char*>(signing_input.data()), signing_input.size(),
          public_key.data()) != 0) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "JWT EdDSA signature verification failed"));
  }

  StrictJwtJsonParser h_parser(*header_json);
  auto header = h_parser.parse_object();
  if (!header) {
    return std::unexpected(header.error());
  }
  const auto get_str = [](const auto& obj, std::string_view key) -> std::optional<std::string> {
    const auto it = obj.find(key);
    if (it == obj.end()) {
      return std::nullopt;
    }
    const auto* val = std::get_if<std::string>(&it->second.data);
    return val != nullptr ? std::optional<std::string>(*val) : std::nullopt;
  };
  const auto get_int = [](const auto& obj, std::string_view key) -> std::optional<std::int64_t> {
    const auto it = obj.find(key);
    if (it == obj.end()) {
      return std::nullopt;
    }
    const auto* val = std::get_if<std::int64_t>(&it->second.data);
    return val != nullptr ? std::optional<std::int64_t>(*val) : std::nullopt;
  };

  if (get_str(*header, "alg") != "EdDSA") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "JWT alg must strictly equal EdDSA"));
  }
  const auto kid = get_str(*header, "kid");
  if (!kid || (!expected_kid.empty() && *kid != expected_kid)) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "JWT kid mismatch"));
  }

  StrictJwtJsonParser p_parser(*payload_json);
  auto payload = p_parser.parse_object();
  if (!payload) {
    return std::unexpected(payload.error());
  }
  const auto iss = get_str(*payload, "iss");
  const auto aud = get_str(*payload, "aud");
  const auto sub = get_str(*payload, "sub");
  const auto jti = get_str(*payload, "jti");
  const auto client_id = get_str(*payload, "client_id");
  const auto scope = get_str(*payload, "scope");
  const auto iat = get_int(*payload, "iat");
  const auto exp = get_int(*payload, "exp");
  if (!iss || !aud || !sub || !jti || !client_id || !scope || !iat || !exp) {
    return std::unexpected(Error::make(ErrorCode::permission_denied, "JWT missing required claims"));
  }
  if (*iss != expected_issuer || *aud != expected_audience) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "JWT issuer or audience mismatch"));
  }
  const bool bad_times =
      (*iat < 0 || *exp <= *iat || now_epoch_seconds < 0 ||
       *exp - *iat > MAX_PAT_TTL_SECONDS ||
       now_epoch_seconds > std::numeric_limits<std::int64_t>::max() - crypto::MAX_CLOCK_SKEW_SECONDS ||
       *exp < (now_epoch_seconds > crypto::MAX_CLOCK_SKEW_SECONDS
                   ? now_epoch_seconds - crypto::MAX_CLOCK_SKEW_SECONDS
                   : 0) ||
       *iat > now_epoch_seconds + crypto::MAX_CLOCK_SKEW_SECONDS);
  if (bad_times) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "JWT expired or outside clock skew window"));
  }
  return OAuthJwtClaims{*iss, *aud, *sub, *jti, *client_id, *scope, *iat, *exp};
}

auto create_authorization_code(db::PgTransaction& tx, std::string_view client_id,
                               std::string_view principal_id, std::string_view redirect_uri,
                               std::string_view code_challenge,
                               std::string_view code_challenge_method,
                               std::span<const std::string> scopes, std::int64_t ttl_seconds)
    -> Result<std::string> {
  if (code_challenge_method != "S256") {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "only PKCE S256 is permitted"));
  }
  if (!is_valid_uuid_text(principal_id) || client_id.empty() || redirect_uri.empty() ||
      !is_valid_s256_challenge(code_challenge) || scopes.empty() || ttl_seconds <= 0 ||
      ttl_seconds > MAX_OAUTH_CODE_TTL_SECONDS) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid OAuth authorization code parameters"));
  }
  auto parsed_scopes = authz::parse_capability_mask(scopes);
  if (!parsed_scopes || parsed_scopes->is_empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid OAuth scope capability"));
  }

  constexpr std::string_view client_sql =
      "SELECT redirect_uris::text, allowed_scopes::text FROM oauth_clients WHERE id = $1";
  const std::array<db::PgParam, 1> c_params{db::PgParam::text(client_id)};
  auto c_res = tx.exec_params(client_sql, c_params);
  if (!c_res) {
    return std::unexpected(c_res.error());
  }
  if (c_res->row_count() != 1) {
    return std::unexpected(Error::make(ErrorCode::not_found, "oauth client not found"));
  }
  const auto registered_uris = parse_pg_text_array(c_res->text(0, 0));
  if (std::find(registered_uris.begin(), registered_uris.end(), redirect_uri) ==
      registered_uris.end()) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "redirect_uri does not match client allowlist"));
  }
  const auto allowed_scopes = parse_pg_text_array(c_res->text(0, 1));
  for (const auto& scope : scopes) {
    if (std::find(allowed_scopes.begin(), allowed_scopes.end(), scope) == allowed_scopes.end()) {
      return std::unexpected(
          Error::make(ErrorCode::permission_denied, "requested OAuth scope not allowed"));
    }
  }

  auto code = random_b64url_bytes(32);
  if (!code) {
    return std::unexpected(code.error());
  }
  const auto code_hash = sha256_string(*code);
  constexpr std::string_view ins_sql =
      "INSERT INTO oauth_authorization_codes ("
      "  code_hash, client_id, principal_id, redirect_uri, code_challenge,"
      "  code_challenge_method, scopes, expires_at"
      ") VALUES ("
      "  $1::bytea, $2, $3::uuid, $4, $5, 'S256', $6::text[],"
      "  now() + make_interval(secs => $7::double precision)"
      ")";
  const std::array<db::PgParam, 7> ins_params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(code_hash))),
      db::PgParam::text(client_id),
      db::PgParam::text(principal_id),
      db::PgParam::text(redirect_uri),
      db::PgParam::text(code_challenge),
      db::PgParam::text(format_pg_text_array(scopes)),
      db::PgParam::int64(ttl_seconds),
  };
  auto ins_res = tx.exec_params(ins_sql, ins_params);
  if (!ins_res) {
    sodium_memzero(code->data(), code->size());
    return std::unexpected(ins_res.error());
  }
  return *code;
}

auto exchange_authorization_code(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                                 std::string_view client_id, std::string_view code,
                                 std::string_view redirect_uri, std::string_view code_verifier,
                                 std::string_view issuer, std::string_view audience,
                                 std::int64_t access_ttl_seconds,
                                 std::int64_t refresh_ttl_seconds) -> Result<OAuthExchangeResult> {
  OAuthExchangeResult out;
  if (code.empty() || client_id.empty() || redirect_uri.empty()) {
    out.failure_reason = "missing_oauth_parameters";
    return out;
  }
  const auto code_hash = sha256_string(code);
  constexpr std::string_view consume_sql =
      "UPDATE oauth_authorization_codes"
      " SET consumed_at = now()"
      " WHERE code_hash = $1::bytea AND consumed_at IS NULL AND expires_at > now()"
      " RETURNING client_id, principal_id::text, redirect_uri, code_challenge,"
      "           code_challenge_method, scopes::text";
  const std::array<db::PgParam, 1> consume_params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(code_hash))),
  };
  auto res = tx.exec_params(consume_sql, consume_params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    out.failure_reason = "code_invalid_expired_or_consumed";
    return out;
  }
  if (res->text(0, 0) != client_id || res->text(0, 2) != redirect_uri) {
    out.failure_reason = "client_or_redirect_mismatch";
    return out;
  }
  auto pkce_res = verify_pkce_s256(code_verifier, res->text(0, 3), res->text(0, 4));
  if (!pkce_res) {
    out.failure_reason = "pkce_verification_failed";
    return out;
  }
  const auto scope_names = parse_pg_text_array(res->text(0, 5));
  auto family_id = generate_uuid_v7();
  if (!family_id) {
    return std::unexpected(family_id.error());
  }
  return issue_tokens_for_scopes(tx, sealer, client_id, res->text(0, 1), *family_id, scope_names,
                                 issuer, audience, access_ttl_seconds, refresh_ttl_seconds);
}

auto exchange_refresh_token(db::PgTransaction& tx, const crypto::EnvelopeSealer& sealer,
                            std::string_view client_id, std::string_view refresh_token,
                            std::string_view issuer, std::string_view audience,
                            std::int64_t access_ttl_seconds, std::int64_t refresh_ttl_seconds)
    -> Result<OAuthExchangeResult> {
  OAuthExchangeResult out;
  if (refresh_token.empty() || client_id.empty()) {
    out.failure_reason = "missing_refresh_parameters";
    return out;
  }
  const auto token_hash = sha256_string(refresh_token);
  constexpr std::string_view lock_sql =
      "SELECT id::text, principal_id::text, client_id, family_id::text, scopes::text,"
      "       (rotated_at IS NOT NULL)::text,"
      "       (revoked_at IS NOT NULL)::text,"
      "       (expires_at <= now())::text"
      " FROM oauth_refresh_tokens"
      " WHERE token_hash = $1::bytea"
      " FOR UPDATE";
  const std::array<db::PgParam, 1> lock_params{
      db::PgParam::binary(as_bytes(std::span<const std::uint8_t>(token_hash))),
  };
  auto res = tx.exec_params(lock_sql, lock_params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    out.failure_reason = "refresh_token_not_found";
    return out;
  }
  if (res->text(0, 2) != client_id) {
    out.failure_reason = "refresh_client_mismatch";
    return out;
  }
  if (res->text(0, 6) == "t" || res->text(0, 6) == "true") {
    out.failure_reason = "refresh_token_revoked";
    return out;
  }
  if (res->text(0, 7) == "t" || res->text(0, 7) == "true") {
    out.failure_reason = "refresh_token_expired";
    return out;
  }
  const std::string family_id(res->text(0, 3));
  if (res->text(0, 5) == "t" || res->text(0, 5) == "true") {
    constexpr std::string_view revoke_sql =
        "UPDATE oauth_refresh_tokens"
        " SET revoked_at = now(), revocation_reason = 'reuse_detected'"
        " WHERE family_id = $1::uuid AND revoked_at IS NULL";
    const std::array<db::PgParam, 1> rev_params{db::PgParam::text(family_id)};
    auto rev_res = tx.exec_params(revoke_sql, rev_params);
    if (!rev_res) {
      return std::unexpected(rev_res.error());
    }
    out.theft_detected = true;
    out.failure_reason = "refresh_token_reuse_detected";
    return out;
  }

  constexpr std::string_view mark_sql =
      "UPDATE oauth_refresh_tokens SET rotated_at = now()"
      " WHERE id = $1::uuid AND rotated_at IS NULL AND revoked_at IS NULL";
  const std::array<db::PgParam, 1> mark_params{db::PgParam::text(res->text(0, 0))};
  auto mark_res = tx.exec_params(mark_sql, mark_params);
  if (!mark_res) {
    return std::unexpected(mark_res.error());
  }
  if (mark_res->affected_rows() != 1) {
    return std::unexpected(Error::make(ErrorCode::conflict, "concurrent refresh token rotation"));
  }
  const auto scope_names = parse_pg_text_array(res->text(0, 4));
  return issue_tokens_for_scopes(tx, sealer, client_id, res->text(0, 1), family_id, scope_names,
                                 issuer, audience, access_ttl_seconds, refresh_ttl_seconds);
}

}  // namespace cms::auth
