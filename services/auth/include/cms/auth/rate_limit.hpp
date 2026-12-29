#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string_view>

#include <cms/cache/l1_valkey.hpp>
#include <cms/error.hpp>
#include <cms/rpc/config.hpp>

namespace cms::auth {

/// @brief TLS Valkey-backed auth rate limit settings (ADR 0092).
struct AuthRateLimitConfig {
  cms::cache::ValkeyConfig valkey;
  std::int64_t account_source_limit{5};
  std::int64_t account_source_window_seconds{300};
  std::int64_t source_limit{100};
  std::int64_t source_window_seconds{60};
  std::int64_t soft_account_limit{20};
  std::int64_t soft_account_window_seconds{3};
};

/// @brief Warm Valkey settings loaded from CMS_VALKEY_* and CMS_MTLS_* fallbacks.
[[nodiscard]] auto load_auth_rate_limit_config(const cms::rpc::EnvLookup& lookup = {})
    -> Result<AuthRateLimitConfig>;

/// @brief Abstract atomic sliding-window check backed by ValkeyClient in production.
class AuthRateLimitBackend {
 public:
  virtual ~AuthRateLimitBackend() = default;

  [[nodiscard]] virtual auto check(std::string_view bucket_key, std::int64_t max_requests,
                                   std::chrono::milliseconds window)
      -> Result<cms::cache::RateLimitResult> = 0;
};

/// @brief Production backend issuing one atomic Lua EVAL per check via core ValkeyClient.
class ValkeyAuthRateLimitBackend final : public AuthRateLimitBackend {
 public:
  explicit ValkeyAuthRateLimitBackend(cms::cache::ValkeyConfig config);

  [[nodiscard]] auto check(std::string_view bucket_key, std::int64_t max_requests,
                           std::chrono::milliseconds window)
      -> Result<cms::cache::RateLimitResult> override;

 private:
  cms::cache::ValkeyClient client_;
};

}  // namespace cms::auth
