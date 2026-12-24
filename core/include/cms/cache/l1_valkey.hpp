#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <cms/error.hpp>

namespace cms::cache {

/// @brief Fail-loud Valkey connection and cache policy configuration.
struct ValkeyConfig {
  std::string host;
  std::uint16_t port{0};
  std::string password_env_name;
  std::uint32_t default_ttl_seconds{0};
  std::size_t max_entries{0};
};

/// @brief Validates ValkeyConfig naming every missing or invalid field in one error.
/// @param config Configuration to check.
/// @return Success or invalid_argument error.
[[nodiscard]] auto validate_valkey_config(const ValkeyConfig& config) -> Result<void>;

/// @brief Formats a namespaced Valkey key as "cms:<ns>:<key>".
/// @param ns Cache namespace without colons or whitespace.
/// @param key Entry key without whitespace or control characters.
/// @return Formatted key or invalid_argument error.
[[nodiscard]] auto format_cache_key(std::string_view ns, std::string_view key)
    -> Result<std::string>;

/// @brief Thread-safe bounded LRU cache keyed by (namespace, key) using monotonic clock TTLs.
class L1Cache {
 public:
  /// @brief Constructs an L1 LRU cache with the specified maximum entry count.
  /// @param capacity Maximum cached entries.
  explicit L1Cache(std::size_t capacity);

  L1Cache(const L1Cache&) = delete;
  auto operator=(const L1Cache&) -> L1Cache& = delete;
  L1Cache(L1Cache&&) = delete;
  auto operator=(L1Cache&&) -> L1Cache& = delete;
  ~L1Cache() = default;

  /// @brief Inserts or replaces an entry with a monotonic TTL, evicting LRU entries if full.
  /// @param ns Entry namespace.
  /// @param key Entry key within the namespace.
  /// @param value Cached value bytes.
  /// @param ttl Positive time-to-live duration.
  void put(std::string ns, std::string key, std::string value, std::chrono::seconds ttl);

  /// @brief Retrieves an unexpired entry and promotes it to most-recently-used.
  /// @param ns Entry namespace.
  /// @param key Entry key within the namespace.
  /// @return Cached value or std::nullopt when absent or expired.
  [[nodiscard]] auto get(std::string_view ns, std::string_view key) -> std::optional<std::string>;

  /// @brief Removes a single (namespace, key) entry.
  /// @param ns Entry namespace.
  /// @param key Entry key within the namespace.
  /// @return True when an entry was removed.
  auto invalidate(std::string_view ns, std::string_view key) -> bool;

  /// @brief Removes every entry belonging to a namespace.
  /// @param ns Namespace to clear.
  /// @return Number of removed entries.
  auto invalidate_namespace(std::string_view ns) -> std::size_t;

  /// @brief Clears every entry in the cache (called on Valkey reconnect).
  void flush_all();

  /// @brief Current entry count including not-yet-pruned expired items.
  /// @return Number of stored entries.
  [[nodiscard]] auto size() const -> std::size_t;

  /// @brief Maximum entry capacity.
  /// @return Configured capacity.
  [[nodiscard]] auto capacity() const noexcept -> std::size_t;

 private:
  struct EntryKey {
    std::string ns;
    std::string key;

    friend auto operator==(const EntryKey&, const EntryKey&) noexcept -> bool = default;
  };

  struct EntryKeyHash {
    auto operator()(const EntryKey& value) const noexcept -> std::size_t;
  };

  struct Entry {
    EntryKey entry_key;
    std::string value;
    std::chrono::steady_clock::time_point expires_at;
  };

  using EntryList = std::list<Entry>;

  std::size_t capacity_;
  mutable std::mutex mutex_;
  EntryList entries_;
  std::unordered_map<EntryKey, EntryList::iterator, EntryKeyHash> index_;
};

}  // namespace cms::cache
