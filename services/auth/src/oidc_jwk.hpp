#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Parsed public JSON Web Key used to verify ID token signatures.
struct JwkPublicKey {
  std::string kid;
  std::string kty;
  std::string crv;
  std::string alg;
  std::vector<std::uint8_t> rsa_n;
  std::vector<std::uint8_t> rsa_e;
  std::vector<std::uint8_t> ec_x;
  std::vector<std::uint8_t> ec_y;
  std::vector<std::uint8_t> okp_x;
};

/// @brief Parses a JWKS JSON document into supported public keys (RSA/EC/OKP).
[[nodiscard]] auto parse_jwks_document(std::string_view json)
    -> Result<std::vector<JwkPublicKey>>;

/// @brief Verifies a JWT signature (RS256, ES256, or EdDSA) against @p key.
[[nodiscard]] auto verify_jwk_signature(const JwkPublicKey& key, std::string_view alg,
                                        std::span<const std::uint8_t> signing_input,
                                        std::span<const std::uint8_t> signature)
    -> Result<void>;

}  // namespace cms::auth
