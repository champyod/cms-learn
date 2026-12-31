#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/cache/l1_valkey.hpp>
#include <cms/error.hpp>

namespace cms::bank {

inline constexpr std::string_view BANK_CACHE_NAMESPACE = "bank";

/// @brief Loads the bank cache configuration from CMS_VALKEY_* environment variables.
[[nodiscard]] auto load_bank_valkey_config_from_env() -> Result<cms::cache::ValkeyConfig>;

/// @brief Tiered L1Valkey cache for bank read paths with response serialization.
class BankCache {
 public:
  /// @brief Constructs the cache from a validated Valkey configuration.
  explicit BankCache(cms::cache::ValkeyConfig config);

  /// @brief Reads cached GetTask response bytes for an explicitly versioned published task.
  [[nodiscard]] auto get_task(std::string_view task_id, std::int32_t task_version,
                              std::string_view locale, std::string_view locale_tag, bool preview)
      -> std::optional<std::string>;

  /// @brief Stores serialized GetTask response bytes in the tiered cache.
  void put_task(std::string_view task_id, std::int32_t task_version, std::string_view locale,
                std::string_view locale_tag, bool preview, std::string_view serialized);

  /// @brief Reads cached GetMasteryProfile response bytes for a principal.
  [[nodiscard]] auto get_mastery(std::string_view principal_id)
      -> std::optional<std::string>;

  /// @brief Stores serialized GetMasteryProfile response bytes in the tiered cache.
  void put_mastery(std::string_view principal_id, std::string_view serialized);

  /// @brief Invalidates every bank cache entry (task writes, publish, visibility changes).
  void invalidate_bank_namespace();

  /// @brief Invalidates one principal's cached mastery profile.
  void invalidate_mastery(std::string_view principal_id);

  /// @brief Applies a cms.control.cache.invalidate event to the bank cache.
  void invalidate_from_event(std::string_view cache_namespace,
                             std::span<const std::string> keys);

  /// @brief Health probe against Valkey.
  [[nodiscard]] auto ping() -> Result<void>;

 private:
  std::size_t capacity_;
  std::chrono::seconds ttl_;
  cms::cache::L1Valkey cache_;
};

}  // namespace cms::bank
