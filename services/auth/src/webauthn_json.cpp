#include <cms/auth/webauthn_json.hpp>

#include <algorithm>

#include <cms/auth/base64url.hpp>
#include <cms/auth/cbor.hpp>
#include <cms/auth/json_lite.hpp>

namespace cms::auth {
namespace {

constexpr std::size_t MAX_CLIENT_DATA_BYTES = 16384;
constexpr std::size_t MAX_AUTH_DATA_BYTES = 16384;
constexpr std::size_t MAX_SIGNATURE_BYTES = 512;
constexpr std::size_t MAX_CREDENTIAL_ID_BYTES = 1023;
constexpr std::size_t MAX_USER_HANDLE_BYTES = 64;

auto invalid(std::string_view message) -> Error {
  return Error::make(ErrorCode::invalid_argument, message);
}

auto decode_field(const JsonValue& obj, std::string_view key, std::size_t max_bytes)
    -> Result<std::vector<std::uint8_t>> {
  auto text = obj.string_at(key);
  if (!text) {
    return std::unexpected(invalid("WebAuthn JSON missing base64url field"));
  }
  auto bytes = decode_b64url(*text);
  if (!bytes) {
    return std::unexpected(invalid("WebAuthn JSON contains malformed base64url"));
  }
  if (bytes->empty() || bytes->size() > max_bytes) {
    return std::unexpected(invalid("WebAuthn JSON field length out of bounds"));
  }
  return bytes;
}

auto decode_credential_id(const JsonValue& root) -> Result<std::vector<std::uint8_t>> {
  auto id = decode_field(root, "id", MAX_CREDENTIAL_ID_BYTES);
  if (!id) {
    return id;
  }
  if (const auto* raw_id = root.find("rawId"); raw_id != nullptr) {
    auto raw = decode_b64url(raw_id->string_value);
    if (!raw || raw->size() != id->size() ||
        !std::equal(raw->begin(), raw->end(), id->begin())) {
      return std::unexpected(invalid("WebAuthn rawId does not match id"));
    }
  }
  return id;
}

auto require_response(const JsonValue& root) -> Result<const JsonValue*> {
  const auto* response = root.find("response");
  if (response == nullptr || !response->is_object()) {
    return std::unexpected(invalid("WebAuthn JSON missing response object"));
  }
  return response;
}

auto bytes_to_text(const std::vector<std::uint8_t>& bytes) -> Result<std::string> {
  if (bytes.size() > MAX_CLIENT_DATA_BYTES) {
    return std::unexpected(invalid("WebAuthn clientDataJSON exceeds size limit"));
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

}  // namespace

auto parse_attestation_json(std::string_view json) -> Result<ParsedAttestation> {
  auto root = parse_json(json);
  if (!root || !root->is_object()) {
    return std::unexpected(invalid("attestation_json must be a JSON object"));
  }
  auto cred_id = decode_credential_id(*root);
  if (!cred_id) {
    return std::unexpected(cred_id.error());
  }
  auto response = require_response(*root);
  if (!response) {
    return std::unexpected(response.error());
  }
  auto client_data_bytes = decode_field(**response, "clientDataJSON", MAX_CLIENT_DATA_BYTES);
  auto attestation_bytes = decode_field(**response, "attestationObject", MAX_AUTH_DATA_BYTES);
  if (!client_data_bytes) {
    return std::unexpected(client_data_bytes.error());
  }
  if (!attestation_bytes) {
    return std::unexpected(attestation_bytes.error());
  }
  auto client_data = bytes_to_text(*client_data_bytes);
  if (!client_data) {
    return std::unexpected(client_data.error());
  }
  auto parsed = parse_attestation_object(*attestation_bytes);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  if (parsed->credential_id.size() != cred_id->size() ||
      !std::equal(parsed->credential_id.begin(), parsed->credential_id.end(), cred_id->begin())) {
    return std::unexpected(invalid("attestation credential id mismatch"));
  }
  if (parsed->raw.size() > MAX_AUTH_DATA_BYTES) {
    return std::unexpected(invalid("WebAuthn authenticator data exceeds size limit"));
  }
  return ParsedAttestation{std::move(*cred_id), std::move(*client_data), std::move(parsed->raw),
                           std::move(parsed->public_key_cose), parsed->sign_count};
}

auto parse_assertion_json(std::string_view json) -> Result<ParsedAssertion> {
  auto root = parse_json(json);
  if (!root || !root->is_object()) {
    return std::unexpected(invalid("assertion_json must be a JSON object"));
  }
  auto cred_id = decode_credential_id(*root);
  if (!cred_id) {
    return std::unexpected(cred_id.error());
  }
  auto response = require_response(*root);
  if (!response) {
    return std::unexpected(response.error());
  }
  auto client_data_bytes = decode_field(**response, "clientDataJSON", MAX_CLIENT_DATA_BYTES);
  auto auth_data = decode_field(**response, "authenticatorData", MAX_AUTH_DATA_BYTES);
  auto signature = decode_field(**response, "signature", MAX_SIGNATURE_BYTES);
  if (!client_data_bytes) {
    return std::unexpected(client_data_bytes.error());
  }
  if (!auth_data) {
    return std::unexpected(auth_data.error());
  }
  if (!signature) {
    return std::unexpected(signature.error());
  }
  auto client_data = bytes_to_text(*client_data_bytes);
  if (!client_data) {
    return std::unexpected(client_data.error());
  }
  std::optional<std::vector<std::uint8_t>> user_handle;
  if (const auto* handle = (*response)->find("userHandle");
      handle != nullptr && handle->is_string() && !handle->string_value.empty()) {
    auto decoded = decode_b64url(handle->string_value);
    if (!decoded || decoded->empty() || decoded->size() > MAX_USER_HANDLE_BYTES) {
      return std::unexpected(invalid("WebAuthn userHandle malformed"));
    }
    user_handle = std::move(*decoded);
  }
  return ParsedAssertion{std::move(*cred_id), std::move(*client_data), std::move(*auth_data),
                         std::move(*signature), std::move(user_handle)};
}

}  // namespace cms::auth
