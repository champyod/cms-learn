#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>
#include <grpcpp/security/auth_metadata_processor.h>
#include <grpcpp/support/client_interceptor.h>
#include <grpcpp/support/server_interceptor.h>

#include <cms/crypto/paseto.hpp>
#include <cms/error.hpp>
#include <cms/rpc/mtls_metadata.hpp>

namespace cms::rpc {

inline constexpr std::string_view ASSERTION_ISSUER_DEFAULT = "cms-auth";
inline constexpr std::string_view CALLER_GATEWAY_SAN = "cms-gateway";
inline constexpr std::string_view CALLER_CONTROL_SAN = "cms-control";
inline constexpr std::string_view CALLER_GENERATOR_SAN = "cms-generator";
inline constexpr std::string_view CALLER_SUBMISSION_SAN = "cms-submission";
inline constexpr std::string_view CALLER_CLASSROOM_SAN = "cms-classroom";
inline constexpr std::string_view GET_JWKS_METHOD = "/cms.v1.AuthService/GetJwks";
inline constexpr std::string_view MINT_ASSERTION_METHOD = "/cms.v1.AuthService/MintServiceAssertion";

/// @brief Caller identity proved for the current RPC by mTLS plus a verified PASETO assertion.
struct VerifiedCall {
  crypto::AssertionClaims claims;
  std::string peer_san;
  std::string caller_service;
  std::string request_id;
  std::string traceparent;
  bool assertion_verified{false};
};

/// @brief Server-side policy for incoming East-West assertions.
struct IncomingAssertionPolicy {
  std::string expected_audience;
  std::string expected_issuer{ASSERTION_ISSUER_DEFAULT};
  std::vector<std::string> allowed_peer_sans{};
  std::vector<std::string> extra_exempt_methods;
  std::int64_t max_clock_skew_seconds{5};
  std::int64_t max_ttl_seconds{300};
};

/// @brief Key lookup used to verify assertion signatures; unknown kids must fail closed.
class AssertionKeySource {
 public:
  virtual ~AssertionKeySource() = default;

  /// @brief Returns the Ed25519 public key for @p kid or an error.
  [[nodiscard]] virtual auto public_key_for(std::string_view kid)
      -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> = 0;
};

/// @brief Fixed in-memory key set for services that hold their own signing key or tests.
class StaticKeySource final : public AssertionKeySource {
 public:
  /// @brief Registers a raw 32-byte Ed25519 public key under @p kid.
  void add_key(std::string_view kid,
               std::span<const std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES> public_key);

  /// @brief Registers the public half of an Ed25519 keypair under @p kid.
  void add_keypair(std::string_view kid, const crypto::Ed25519Keypair& keypair);

  [[nodiscard]] auto public_key_for(std::string_view kid)
      -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> override;

 private:
  std::mutex mutex_;
  std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>, std::less<>>
      keys_;
};

/// @brief Parses an RFC 7517 JWKS document into Ed25519 public keys keyed by kid.
[[nodiscard]] auto parse_jwks_keys(std::string_view jwks_json)
    -> Result<std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>>>;

/// @brief JWKS key cache backed by AuthService.GetJwks over an established mTLS channel.
///
/// Network refreshes run outside the cache lock under `rpc_deadline`, so one stalled
/// AuthService never freezes verification or blocks readers of a still-valid cache.
class JwksKeySource final : public AssertionKeySource {
 public:
  struct Options {
    std::shared_ptr<grpc::Channel> auth_channel;
    std::chrono::seconds cache_ttl{3600};
    std::chrono::seconds min_refresh_interval{5};
    // Zero resolves CMS_RPC_UPSTREAM_DEADLINE_MS (default 5s).
    std::chrono::milliseconds rpc_deadline{0};
  };

  explicit JwksKeySource(Options options);

  [[nodiscard]] auto public_key_for(std::string_view kid)
      -> Result<std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>> override;

 private:
  using KeyMap = std::map<std::string, std::array<std::uint8_t, crypto::ED25519_PUBLIC_KEY_BYTES>>;

  [[nodiscard]] auto fetch_keys(const std::shared_ptr<grpc::Channel>& channel) -> Result<KeyMap>;

  Options options_;
  std::chrono::milliseconds deadline_;
  std::mutex mutex_;
  std::condition_variable refresh_finished_;
  KeyMap keys_;
  std::chrono::steady_clock::time_point refreshed_at_{};
  std::chrono::steady_clock::time_point last_attempt_{};
  bool fetched_{false};
  bool has_attempt_{false};
  bool refreshing_{false};
};

/// @brief Verifies one incoming RPC's peer SAN and assertion metadata.
class CallAuthenticator {
 public:
  CallAuthenticator(std::shared_ptr<AssertionKeySource> keys, IncomingAssertionPolicy policy);

  /// @brief Verifies @p context for @p method (full gRPC path) and returns the proven caller.
  [[nodiscard]] auto verify(const grpc::ServerContextBase& context, std::string_view method,
                            std::int64_t now_epoch_seconds = 0) const
      -> Result<VerifiedCall>;

  /// @brief Verifies transport metadata and peer auth context before handler dispatch.
  [[nodiscard]] auto verify_auth_metadata(
      const grpc::AuthMetadataProcessor::InputMetadata& metadata,
      const grpc::AuthContext& auth_context,
      std::string_view method,
      std::int64_t now_epoch_seconds = 0) const -> Result<VerifiedCall>;

  [[nodiscard]] auto policy() const noexcept -> const IncomingAssertionPolicy& { return policy_; }

 private:
  std::shared_ptr<AssertionKeySource> keys_;
  IncomingAssertionPolicy policy_;
};

/// @brief Whether @p method is exempt from assertion metadata (JWKS/mint/health/reflection).
[[nodiscard]] auto is_exempt_grpc_method(std::string_view method,
                                         const IncomingAssertionPolicy& policy) -> bool;

/// @brief Verified call for the current thread set by the server interceptor, nullptr otherwise.
[[nodiscard]] auto current_call() noexcept -> const VerifiedCall*;

/// @brief Returns the current thread's verified call or permission_denied.
[[nodiscard]] auto require_current_call() -> Result<VerifiedCall>;

/// @brief Transport-level gRPC processor rejecting unauthenticated RPCs before handler execution.
class AssertionAuthMetadataProcessor final : public grpc::AuthMetadataProcessor {
 public:
  explicit AssertionAuthMetadataProcessor(std::shared_ptr<CallAuthenticator> authenticator);

  [[nodiscard]] auto IsBlocking() const -> bool override { return true; }

  auto Process(const InputMetadata& auth_metadata,
               grpc::AuthContext* context,
               OutputMetadata* consumed_auth_metadata,
               OutputMetadata* response_metadata) -> grpc::Status override;

 private:
  std::shared_ptr<CallAuthenticator> authenticator_;
};

/// @brief Server interceptor that verifies every non-exempt RPC before its handler runs.
class AssertionServerInterceptorFactory final
    : public grpc::experimental::ServerInterceptorFactoryInterface {
 public:
  explicit AssertionServerInterceptorFactory(std::shared_ptr<CallAuthenticator> authenticator);

  grpc::experimental::Interceptor* CreateServerInterceptor(
      grpc::experimental::ServerRpcInfo* info) override;

 private:
  std::shared_ptr<CallAuthenticator> authenticator_;
};

/// @brief Subject carried by an outgoing assertion (end user or service principal).
struct AssertionSubject {
  std::string sub;
  std::string actor_kind{"service"};
  std::vector<std::string> caps;
  std::string session_id;
  std::string credential_id;
};

/// @brief Per-call outgoing assertion context.
struct OutgoingCallOptions {
  std::string target_service;
  AssertionSubject subject;
  std::string request_id;
  std::string traceparent;
  std::string precomputed_assertion;
};

/// @brief Minted or forwarded outgoing assertion token.
struct OutgoingAssertion {
  std::string token;
  std::int64_t expires_at_epoch{0};
};

/// @brief Supplies short-lived assertions for outbound East-West calls.
class AssertionProvider {
 public:
  virtual ~AssertionProvider() = default;

  [[nodiscard]] virtual auto acquire(const OutgoingCallOptions& options)
      -> Result<OutgoingAssertion> = 0;
};

/// @brief Returns one fixed token; used by tests and single-principal callers.
class StaticAssertionProvider final : public AssertionProvider {
 public:
  StaticAssertionProvider(std::string token, std::int64_t expires_at_epoch);

  [[nodiscard]] auto acquire(const OutgoingCallOptions& options)
      -> Result<OutgoingAssertion> override;

 private:
  std::string token_;
  std::int64_t expires_at_epoch_;
};

/// @brief Mints assertions through AuthService.MintServiceAssertion over mTLS and caches by subject.
class AuthAssertionProvider final : public AssertionProvider {
 public:
  struct Options {
    std::shared_ptr<grpc::Channel> auth_channel;
    std::int64_t ttl_seconds{60};
    // Zero resolves CMS_RPC_UPSTREAM_DEADLINE_MS (default 5s).
    std::chrono::milliseconds rpc_deadline{0};
  };

  explicit AuthAssertionProvider(Options options);

  [[nodiscard]] auto acquire(const OutgoingCallOptions& options)
      -> Result<OutgoingAssertion> override;

 private:
  struct Cached {
    std::string token;
    std::int64_t expires_at_epoch{0};
  };

  Options options_;
  std::chrono::milliseconds deadline_;
  std::mutex mutex_;
  std::map<std::string, Cached, std::less<>> cache_;
};

/// @brief Stamps assertion, request-id and traceparent on an outbound ClientContext.
[[nodiscard]] auto stamp_outgoing_metadata(grpc::ClientContext& context,
                                           AssertionProvider& provider,
                                           const OutgoingCallOptions& options) -> Result<void>;

/// @brief Client interceptor that adds assertion metadata to calls lacking it.
class AssertionClientInterceptorFactory final
    : public grpc::experimental::ClientInterceptorFactoryInterface {
 public:
  AssertionClientInterceptorFactory(std::shared_ptr<AssertionProvider> provider,
                                    OutgoingCallOptions default_call);

  grpc::experimental::Interceptor* CreateClientInterceptor(
      grpc::experimental::ClientRpcInfo* info) override;

 private:
  std::shared_ptr<AssertionProvider> provider_;
  OutgoingCallOptions default_call_;
};

}  // namespace cms::rpc
