#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Extracted WebAuthn registration authenticator data from a CBOR attestationObject.
struct AttestationAuthData {
  std::vector<std::uint8_t> raw;
  std::vector<std::uint8_t> credential_id;
  std::vector<std::uint8_t> public_key_cose;
  std::int64_t sign_count{0};
  std::uint8_t flags{0};
};

/// @brief Parses a CBOR attestationObject and extracts authData, credential ID, and COSE public key.
[[nodiscard]] auto parse_attestation_object(std::span<const std::uint8_t> cbor)
    -> Result<AttestationAuthData>;

}  // namespace cms::auth
