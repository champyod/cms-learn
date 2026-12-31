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
///
/// Attestation statement verification is not performed: `attStmt` is kept opaque and only the
/// non-attestation format `fmt = "none"` is accepted. Any other format is rejected with
/// `invalid_argument` naming that format, and a missing or duplicate `fmt` key fails the parse.
[[nodiscard]] auto parse_attestation_object(std::span<const std::uint8_t> cbor)
    -> Result<AttestationAuthData>;

}  // namespace cms::auth
