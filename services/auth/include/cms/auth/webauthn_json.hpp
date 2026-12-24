#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::auth {

/// @brief Parsed WebAuthn registration (attestation) JSON envelope.
struct ParsedAttestation {
  std::vector<std::uint8_t> credential_id;
  std::string client_data_json;
  std::vector<std::uint8_t> authenticator_data;
  std::vector<std::uint8_t> public_key_cose;
  std::int64_t sign_count{0};
};

/// @brief Parsed WebAuthn assertion JSON envelope.
struct ParsedAssertion {
  std::vector<std::uint8_t> credential_id;
  std::string client_data_json;
  std::vector<std::uint8_t> authenticator_data;
  std::vector<std::uint8_t> signature;
  std::optional<std::vector<std::uint8_t>> user_handle;
};

/// @brief Parses WebAuthn registration JSON (id, response.clientDataJSON, response.attestationObject).
[[nodiscard]] auto parse_attestation_json(std::string_view json) -> Result<ParsedAttestation>;

/// @brief Parses WebAuthn assertion JSON (id, response.clientDataJSON/authenticatorData/signature).
[[nodiscard]] auto parse_assertion_json(std::string_view json) -> Result<ParsedAssertion>;

}  // namespace cms::auth
