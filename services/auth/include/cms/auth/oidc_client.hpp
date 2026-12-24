#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/auth/oidc_paseto.hpp>
#include <cms/error.hpp>

namespace cms::auth {

/// @brief Minimal HTTP response returned by the OIDC HTTP client.
struct OidcHttpResponse {
  long status{0};
  std::string body;
};

/// @brief Injectable HTTPS transport used for OIDC token and JWKS requests.
class OidcHttpClient {
 public:
  virtual ~OidcHttpClient() = default;
  /// @brief Performs an HTTPS GET request.
  [[nodiscard]] virtual auto get(std::string_view url) -> Result<OidcHttpResponse> = 0;
  /// @brief Performs an HTTPS POST with application/x-www-form-urlencoded body.
  [[nodiscard]] virtual auto post_form(std::string_view url, std::string_view form_body)
      -> Result<OidcHttpResponse> = 0;
};

/// @brief Builds the production libcurl HTTPS client, or an unavailable stub without libcurl.
[[nodiscard]] auto create_oidc_http_client() -> std::unique_ptr<OidcHttpClient>;

/// @brief Signals in-flight OIDC HTTP transfers to abort promptly during process shutdown.
void request_oidc_shutdown() noexcept;

/// @brief Validated runtime OIDC provider configuration loaded from JSON/env.
struct OidcProviderRuntimeConfig {
  std::string provider_id;
  std::string label;
  std::string issuer;
  std::string client_id;
  std::string client_secret;
  std::string authorization_endpoint;
  std::string token_endpoint;
  std::string jwks_uri;
  std::string redirect_uri;
  std::vector<std::string> allowed_domains;
  std::vector<std::string> scopes{"openid", "email", "profile"};

  /// @brief Projects the provider into the auth library callback validation shape.
  [[nodiscard]] auto to_library_config() const -> OidcProviderConfig;
};

/// @brief Parses and validates the OIDC providers JSON document.
[[nodiscard]] auto parse_oidc_providers(std::string_view json_text)
    -> Result<std::vector<OidcProviderRuntimeConfig>>;

/// @brief Reads and parses the OIDC providers JSON file.
[[nodiscard]] auto load_oidc_providers_file(std::string_view path)
    -> Result<std::vector<OidcProviderRuntimeConfig>>;

/// @brief RFC 3986 percent-encodes a query component.
[[nodiscard]] auto url_encode_component(std::string_view text) -> std::string;

/// @brief Builds the authorization redirect URL with state, nonce, and PKCE S256 parameters.
[[nodiscard]] auto build_oidc_authorize_url(const OidcProviderRuntimeConfig& config,
                                            std::string_view state, std::string_view nonce,
                                            std::string_view pkce_challenge) -> Result<std::string>;

/// @brief Result of exchanging an authorization code at the provider token endpoint.
struct OidcTokenExchange {
  std::string id_token;
  std::string access_token;
};

/// @brief Exchanges an authorization code for tokens using client_secret and PKCE verifier.
[[nodiscard]] auto exchange_oidc_code(OidcHttpClient& http,
                                      const OidcProviderRuntimeConfig& config,
                                      std::string_view code, std::string_view redirect_uri,
                                      std::string_view code_verifier) -> Result<OidcTokenExchange>;

/// @brief Verifies provider ID tokens against cached JWKS documents.
class OidcIdTokenVerifier {
 public:
  explicit OidcIdTokenVerifier(OidcHttpClient* http) : http_(http) {}

  /// @brief Verifies the ID token signature and returns parsed claims for library validation.
  [[nodiscard]] auto verify(const OidcProviderRuntimeConfig& config, std::string_view id_token,
                            std::int64_t now_epoch_seconds) -> Result<OidcIdTokenClaims>;

 private:
  struct CachedKeys;

  OidcHttpClient* http_;
  mutable std::mutex mutex_;
  mutable std::map<std::string, std::pair<std::int64_t, std::shared_ptr<CachedKeys>>> cache_;
};

}  // namespace cms::auth
