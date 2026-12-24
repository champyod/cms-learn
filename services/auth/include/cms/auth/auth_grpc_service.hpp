#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <grpcpp/grpcpp.h>

#include <cms/auth/accounts.hpp>
#include <cms/auth/auth_config.hpp>
#include <cms/auth/principal_flows.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace cms::auth {

/// @brief AssertionKeySource backed by signing_keys public JWKs stored in cms_auth.
class DbAssertionKeySource final : public cms::rpc::AssertionKeySource {
 public:
  explicit DbAssertionKeySource(std::shared_ptr<db::PgPool> pool);

  [[nodiscard]] auto public_key_for(std::string_view kid)
      -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> override;

 private:
  [[nodiscard]] auto load_key(std::string_view kid)
      -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>>;

  std::shared_ptr<db::PgPool> pool_;
  mutable std::mutex mutex_;
  std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>, std::less<>>
      cache_;
};

/// @brief gRPC AuthService implementation over mTLS with verified PASETO caller assertions.
class AuthGrpcService final : public cms::v1::AuthService::Service {
 public:
  AuthGrpcService(AuthServiceConfig& config, std::shared_ptr<db::PgPool> pool,
                  std::unique_ptr<OidcHttpClient> oidc_http = nullptr);

  grpc::Status VerifyBrowserSession(grpc::ServerContext* context,
                                    const cms::v1::VerifyBrowserSessionRequest* request,
                                    cms::v1::VerifyBrowserSessionResponse* response) override;
  grpc::Status CreateBrowserSession(grpc::ServerContext* context,
                                    const cms::v1::CreateBrowserSessionRequest* request,
                                    cms::v1::CreateBrowserSessionResponse* response) override;
  grpc::Status RotateBrowserSession(grpc::ServerContext* context,
                                    const cms::v1::RotateBrowserSessionRequest* request,
                                    cms::v1::RotateBrowserSessionResponse* response) override;
  grpc::Status RevokeBrowserSession(grpc::ServerContext* context,
                                    const cms::v1::RevokeBrowserSessionRequest* request,
                                    cms::v1::RevokeBrowserSessionResponse* response) override;
  grpc::Status ElevateStepUp(grpc::ServerContext* context,
                             const cms::v1::ElevateStepUpRequest* request,
                             cms::v1::ElevateStepUpResponse* response) override;

  grpc::Status RegisterPasskey(grpc::ServerContext* context,
                               const cms::v1::RegisterPasskeyRequest* request,
                               cms::v1::RegisterPasskeyResponse* response) override;
  grpc::Status BeginPasskeyRegistration(
      grpc::ServerContext* context, const cms::v1::BeginPasskeyRegistrationRequest* request,
      cms::v1::BeginPasskeyRegistrationResponse* response) override;
  grpc::Status VerifyPasskeyAssertion(
      grpc::ServerContext* context, const cms::v1::VerifyPasskeyAssertionRequest* request,
      cms::v1::VerifyPasskeyAssertionResponse* response) override;
  grpc::Status BeginPasskeyAssertion(grpc::ServerContext* context,
                                     const cms::v1::BeginPasskeyAssertionRequest* request,
                                     cms::v1::BeginPasskeyAssertionResponse* response) override;
  grpc::Status VerifyTotpOrRecovery(grpc::ServerContext* context,
                                    const cms::v1::VerifyTotpOrRecoveryRequest* request,
                                    cms::v1::VerifyTotpOrRecoveryResponse* response) override;
  grpc::Status BeginOidcAuthorize(grpc::ServerContext* context,
                                  const cms::v1::BeginOidcAuthorizeRequest* request,
                                  cms::v1::BeginOidcAuthorizeResponse* response) override;
  grpc::Status ListOidcProviders(grpc::ServerContext* context,
                                 const cms::v1::ListOidcProvidersRequest* request,
                                 cms::v1::ListOidcProvidersResponse* response) override;
  grpc::Status ExchangeOidcCallback(grpc::ServerContext* context,
                                    const cms::v1::ExchangeOidcCallbackRequest* request,
                                    cms::v1::ExchangeOidcCallbackResponse* response) override;

  grpc::Status CreatePersonalAccessToken(
      grpc::ServerContext* context, const cms::v1::CreatePersonalAccessTokenRequest* request,
      cms::v1::CreatePersonalAccessTokenResponse* response) override;
  grpc::Status RevokePersonalAccessToken(
      grpc::ServerContext* context, const cms::v1::RevokePersonalAccessTokenRequest* request,
      cms::v1::RevokePersonalAccessTokenResponse* response) override;
  grpc::Status IntrospectApiCredential(
      grpc::ServerContext* context, const cms::v1::IntrospectApiCredentialRequest* request,
      cms::v1::IntrospectApiCredentialResponse* response) override;
  grpc::Status ExchangeOAuthToken(grpc::ServerContext* context,
                                  const cms::v1::ExchangeOAuthTokenRequest* request,
                                  cms::v1::ExchangeOAuthTokenResponse* response) override;
  grpc::Status GetJwks(grpc::ServerContext* context, const cms::v1::GetJwksRequest* request,
                       cms::v1::GetJwksResponse* response) override;
  grpc::Status MintServiceAssertion(grpc::ServerContext* context,
                                    const cms::v1::MintServiceAssertionRequest* request,
                                    cms::v1::MintServiceAssertionResponse* response) override;

  grpc::Status ResolvePrincipal(grpc::ServerContext* context,
                                const cms::v1::ResolvePrincipalRequest* request,
                                cms::v1::ResolvePrincipalResponse* response) override;
  grpc::Status ListAccounts(grpc::ServerContext* context,
                            const cms::v1::ListAccountsRequest* request,
                            cms::v1::ListAccountsResponse* response) override;
  grpc::Status GetAccountStats(grpc::ServerContext* context,
                               const cms::v1::GetAccountStatsRequest* request,
                               cms::v1::GetAccountStatsResponse* response) override;
  grpc::Status CloseAccount(grpc::ServerContext* context,
                            const cms::v1::CloseAccountRequest* request,
                            cms::v1::CloseAccountResponse* response) override;

 private:
  template <class T, class Fn>
  auto run_tx(Fn&& fn) -> Result<T> {
    auto conn = pool_->acquire();
    if (!conn) {
      return std::unexpected(conn.error());
    }
    auto tx = db::PgTransaction::begin(*conn);
    if (!tx) {
      return std::unexpected(tx.error());
    }
    auto result = fn(*tx);
    if (!result) {
      // Clean single-use semantics: a failed RPC never leaves a partial write behind.
      (void)tx->rollback();
      return result;
    }
    auto committed = tx->commit();
    if (!committed) {
      return std::unexpected(committed.error());
    }
    return result;
  }

  [[nodiscard]] auto check_rate_limit(std::string_view key) -> Result<void>;
  void record_rate_failure(std::string_view key);
  void record_rate_success(std::string_view key);
  [[nodiscard]] auto check_account_throttle(std::string_view account_key) -> Result<void>;
  void record_account_throttle_failure(std::string_view account_key);
  void record_account_throttle_success(std::string_view account_key);
  [[nodiscard]] auto check_source_rate_limit(std::string_view source_key) -> Result<void>;
  void record_source_rate_failure(std::string_view source_key);
  [[nodiscard]] auto challenge_client_ip(std::string_view challenge_id) -> std::string;
  [[nodiscard]] auto session_client_ip(std::string_view session_id) -> std::string;

  AuthServiceConfig& config_;
  std::shared_ptr<db::PgPool> pool_;
  AuthRateLimiter limiter_{RateLimitConfig{}};
  // Soft per-account throttle: bounded 1-3s delay after many failures from any source, so a
  // victim is never hard-locked by an attacker spreading attempts across sources.
  AuthRateLimiter account_soft_limiter_{RateLimitConfig{
      .max_entries = 8192,
      .max_attempts = 20,
      .window_seconds = 300,
      .base_lockout_seconds = 1,
      .max_lockout_seconds = 3,
  }};
  AuthRateLimiter source_limiter_{RateLimitConfig{
      .max_entries = 4096,
      .max_attempts = 100,
      .window_seconds = 60,
      .base_lockout_seconds = 5,
      .max_lockout_seconds = 30,
  }};
  TotpReplayGuard totp_guard_;
  std::unique_ptr<OidcHttpClient> oidc_http_;
  OidcIdTokenVerifier oidc_verifier_;
};

}  // namespace cms::auth
