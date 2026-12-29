#pragma once

#include <memory>
#include <string_view>

#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/generate/config.hpp>

namespace cms::generate {

inline constexpr std::string_view ACCOUNT_CLOSED_SUBJECT = "cms.domain.auth.account_closed";

/// @brief Deletes generator approval rows owned by @p principal_id (account_closed erasure).
[[nodiscard]] auto erase_approvals_for_principal(cms::db::PgPool& pool, std::string_view principal_id)
    -> Result<std::size_t>;

/// @brief Durable `domain-event-generator` consumer for CMS_DOMAIN_EVENTS (ADR 0088/0091).
class GeneratorDomainConsumer {
 public:
  GeneratorDomainConsumer(const ModelConfig& config, cms::db::PgPool& pool);
  ~GeneratorDomainConsumer();
  GeneratorDomainConsumer(const GeneratorDomainConsumer&) = delete;
  auto operator=(const GeneratorDomainConsumer&) -> GeneratorDomainConsumer& = delete;

  /// @brief Opens the durable pull consumer; fails loudly on missing NATS configuration.
  [[nodiscard]] auto open() -> Result<void>;
  /// @brief Runs the consumer loop until stop().
  [[nodiscard]] auto run() -> Result<void>;
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cms::generate
