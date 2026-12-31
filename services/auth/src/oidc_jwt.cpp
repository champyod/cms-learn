#include <cms/auth/oidc_client.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <cms/auth/base64url.hpp>
#include <cms/auth/json_lite.hpp>

#include "oidc_jwk.hpp"

namespace cms::auth {
namespace {

constexpr std::int64_t JWKS_CACHE_SECONDS = 3600;
constexpr std::size_t MAX_JWT_BYTES = 32768;

struct ParsedJwt {
  std::string alg;
  std::string kid;
  JsonValue payload;
  std::string signing_input;
  std::vector<std::uint8_t> signature;
};

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::permission_denied, message);
}

auto parse_jwt(std::string_view token) -> Result<ParsedJwt> {
  if (token.empty() || token.size() > MAX_JWT_BYTES) {
    return std::unexpected(invalid("JWT size out of bounds"));
  }
  const std::size_t dot1 = token.find('.');
  const std::size_t dot2 = dot1 == std::string_view::npos ? std::string_view::npos
                                                          : token.find('.', dot1 + 1);
  if (dot1 == std::string_view::npos || dot2 == std::string_view::npos ||
      token.find('.', dot2 + 1) != std::string_view::npos) {
    return std::unexpected(invalid("malformed JWT segments"));
  }
  auto header_bytes = decode_b64url(token.substr(0, dot1));
  auto payload_bytes = decode_b64url(token.substr(dot1 + 1, dot2 - dot1 - 1));
  auto signature = decode_b64url(token.substr(dot2 + 1));
  if (!header_bytes || !payload_bytes || !signature) {
    return std::unexpected(invalid("JWT base64url encoding invalid"));
  }
  auto header = parse_json(std::string_view(reinterpret_cast<const char*>(header_bytes->data()),
                                             header_bytes->size()));
  auto payload = parse_json(std::string_view(reinterpret_cast<const char*>(payload_bytes->data()),
                                              payload_bytes->size()));
  if (!header || !header->is_object() || !payload || !payload->is_object()) {
    return std::unexpected(invalid("JWT header or payload is not a JSON object"));
  }
  auto alg = header->string_at("alg");
  if (!alg || (*alg != "RS256" && *alg != "ES256" && *alg != "EdDSA")) {
    return std::unexpected(invalid("unsupported or missing JWT alg"));
  }
  std::string kid;
  if (const auto* kid_val = header->find("kid"); kid_val != nullptr) {
    if (!kid_val->is_string() || kid_val->string_value.empty() || kid_val->string_value.size() > 128) {
      return std::unexpected(invalid("malformed JWT kid"));
    }
    kid = kid_val->string_value;
  }
  ParsedJwt out;
  out.alg = std::move(*alg);
  out.kid = std::move(kid);
  out.payload = std::move(*payload);
  out.signing_input = std::string(token.substr(0, dot2));
  out.signature = std::move(*signature);
  return out;
}

auto select_key(const std::vector<JwkPublicKey>& keys, const ParsedJwt& jwt)
    -> Result<const JwkPublicKey*> {
  if (!jwt.kid.empty()) {
    for (const auto& key : keys) {
      if (key.kid == jwt.kid) {
        if (!key.alg.empty() && key.alg != jwt.alg) {
          return std::unexpected(invalid("JWT alg does not match JWK alg"));
        }
        return &key;
      }
    }
    return std::unexpected(invalid("JWT kid not found in provider JWKS"));
  }
  const JwkPublicKey* match = nullptr;
  for (const auto& key : keys) {
    const bool type_ok = (jwt.alg == "RS256" && key.kty == "RSA") ||
                         (jwt.alg == "ES256" && key.kty == "EC" && key.crv == "P-256") ||
                         (jwt.alg == "EdDSA" && key.kty == "OKP" && key.crv == "Ed25519");
    if (type_ok && (key.alg.empty() || key.alg == jwt.alg)) {
      if (match != nullptr) {
        return std::unexpected(invalid("JWT kid missing with multiple candidate JWKS keys"));
      }
      match = &key;
    }
  }
  if (match == nullptr) {
    return std::unexpected(invalid("no compatible provider JWKS key for JWT"));
  }
  return match;
}

auto read_email_verified(const JsonValue& payload) -> bool {
  const auto* value = payload.find("email_verified");
  if (value == nullptr) {
    return false;
  }
  if (value->type == JsonValue::Type::boolean) {
    return value->boolean_value;
  }
  return value->type == JsonValue::Type::string && value->string_value == "true";
}

auto extract_audience(const JsonValue& payload, std::string_view client_id)
    -> Result<std::string> {
  const auto* aud = payload.find("aud");
  if (aud == nullptr) {
    return std::unexpected(invalid("ID token missing aud claim"));
  }
  if (aud->is_string()) {
    if (aud->string_value != client_id) {
      return std::unexpected(invalid("ID token aud mismatch"));
    }
    return aud->string_value;
  }
  if (aud->is_array()) {
    for (const auto& entry : aud->array_value) {
      if (entry.is_string() && entry.string_value == client_id) {
        return std::string(client_id);
      }
    }
    return std::unexpected(invalid("ID token aud array does not include client_id"));
  }
  return std::unexpected(invalid("ID token aud claim malformed"));
}

auto extract_claims(const JsonValue& payload, const OidcProviderRuntimeConfig& config,
                    std::int64_t now_epoch) -> Result<OidcIdTokenClaims> {
  auto iss = payload.string_at("iss");
  auto sub = payload.string_at("sub");
  auto email = payload.string_at("email");
  auto iat = payload.int_at("iat");
  auto exp = payload.int_at("exp");
  if (!iss || !sub || !email || !iat || !exp) {
    return std::unexpected(invalid("ID token missing required claim"));
  }
  auto aud = extract_audience(payload, config.client_id);
  if (!aud) {
    return std::unexpected(aud.error());
  }
  if (*iss != config.issuer) {
    return std::unexpected(invalid("ID token iss mismatch"));
  }
  if (*exp <= now_epoch - 5 || *iat > now_epoch + 60) {
    return std::unexpected(invalid("ID token expired or iat in far future"));
  }
  OidcIdTokenClaims claims;
  claims.iss = std::move(*iss);
  claims.aud = std::move(*aud);
  claims.sub = std::move(*sub);
  claims.email = std::move(*email);
  claims.email_verified = read_email_verified(payload);
  if (const auto* nonce = payload.find("nonce"); nonce != nullptr && nonce->is_string()) {
    claims.nonce = nonce->string_value;
  }
  if (const auto* name = payload.find("name"); name != nullptr && name->is_string()) {
    claims.display_name = name->string_value;
  } else if (const auto* preferred = payload.find("preferred_username");
             preferred != nullptr && preferred->is_string()) {
    claims.display_name = preferred->string_value;
  }
  claims.iat = *iat;
  claims.exp = *exp;
  return claims;
}

}  // namespace

struct OidcIdTokenVerifier::CachedKeys {
  std::vector<JwkPublicKey> keys;
};

auto OidcIdTokenVerifier::verify(const OidcProviderRuntimeConfig& config,
                                 std::string_view id_token, std::int64_t now_epoch_seconds)
    -> Result<OidcIdTokenClaims> {
  auto jwt = parse_jwt(id_token);
  if (!jwt) {
    return std::unexpected(jwt.error());
  }
  if (http_ == nullptr) {
    return std::unexpected(Error::make(ErrorCode::unavailable, "OIDC HTTP client unavailable"));
  }
  std::shared_ptr<CachedKeys> cached;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cache_.find(config.jwks_uri);
    if (it != cache_.end() && now_epoch_seconds - it->second.first < JWKS_CACHE_SECONDS) {
      cached = it->second.second;
    }
  }
  auto load_jwks = [&]() -> Result<std::shared_ptr<CachedKeys>> {
    auto response = http_->get(config.jwks_uri);
    if (!response) {
      return std::unexpected(response.error());
    }
    if (response->status != 200) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "provider JWKS endpoint returned non-200"));
    }
    auto keys = parse_jwks_document(response->body);
    if (!keys) {
      return std::unexpected(keys.error());
    }
    auto fresh = std::make_shared<CachedKeys>();
    fresh->keys = std::move(*keys);
    std::lock_guard<std::mutex> lock(mutex_);
    cache_[config.jwks_uri] = {now_epoch_seconds, fresh};
    return fresh;
  };
  auto resolve_key = [&]() -> Result<const JwkPublicKey*> {
    if (!cached) {
      auto loaded = load_jwks();
      if (!loaded) {
        return std::unexpected(loaded.error());
      }
      cached = *loaded;
    }
    auto key = select_key(cached->keys, *jwt);
    if (!key) {
      auto reloaded = load_jwks();
      if (!reloaded) {
        return std::unexpected(key.error());
      }
      cached = *reloaded;
      return select_key(cached->keys, *jwt);
    }
    return key;
  };
  auto key = resolve_key();
  if (!key) {
    return std::unexpected(key.error());
  }
  const auto input = std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(jwt->signing_input.data()), jwt->signing_input.size());
  if (auto verified = verify_jwk_signature(**key, jwt->alg, input, jwt->signature); !verified) {
    return std::unexpected(verified.error());
  }
  return extract_claims(jwt->payload, config, now_epoch_seconds);
}

}  // namespace cms::auth
