#include <cms/cache/l1_valkey.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace cms::cache {
namespace {

void append_issue(std::string& errors, std::string_view issue) {
  if (!errors.empty()) {
    errors.append("; ");
  }
  errors.append(issue);
}

auto has_forbidden_segment_char(std::string_view value, bool forbid_colon) noexcept -> bool {
  for (const char ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte <= 0x20U || byte == 0x7FU) {
      return true;
    }
    if (forbid_colon && ch == ':') {
      return true;
    }
  }
  return false;
}

}  // namespace

auto validate_valkey_config(const ValkeyConfig& config) -> Result<void> {
  std::string errors;
  if (config.host.empty()) {
    append_issue(errors, "host is missing");
  }
  if (config.port == 0) {
    append_issue(errors, "port must be in [1, 65535]");
  }
  if (config.password_env_name.empty()) {
    append_issue(errors, "password_env_name is missing");
  }
  if (config.default_ttl_seconds == 0) {
    append_issue(errors, "default_ttl_seconds must be >= 1");
  }
  if (config.max_entries == 0) {
    append_issue(errors, "max_entries must be >= 1");
  }
  if (!errors.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "invalid Valkey config: " + errors));
  }
  return {};
}

auto format_cache_key(std::string_view ns, std::string_view key) -> Result<std::string> {
  if (ns.empty() || has_forbidden_segment_char(ns, true)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "cache namespace must be non-empty without colons, whitespace, or control characters"));
  }
  if (key.empty() || has_forbidden_segment_char(key, false)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "cache key must be non-empty without whitespace or control characters"));
  }
  std::string out;
  out.reserve(4 + ns.size() + 1 + key.size());
  out.append("cms:");
  out.append(ns);
  out.push_back(':');
  out.append(key);
  return out;
}

auto L1Cache::EntryKeyHash::operator()(const EntryKey& value) const noexcept -> std::size_t {
  const auto h1 = std::hash<std::string>{}(value.ns);
  const auto h2 = std::hash<std::string>{}(value.key);
  return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6U) + (h1 >> 2U));
}

L1Cache::L1Cache(std::size_t capacity) : capacity_(capacity) {}

void L1Cache::put(std::string ns, std::string key, std::string value, std::chrono::seconds ttl) {
  std::lock_guard<std::mutex> lock{mutex_};
  EntryKey entry_key{std::move(ns), std::move(key)};
  if (capacity_ == 0 || ttl <= std::chrono::seconds{0}) {
    if (const auto existing = index_.find(entry_key); existing != index_.end()) {
      entries_.erase(existing->second);
      index_.erase(existing);
    }
    return;
  }

  const auto expires_at = std::chrono::steady_clock::now() + ttl;
  if (const auto existing = index_.find(entry_key); existing != index_.end()) {
    existing->second->value = std::move(value);
    existing->second->expires_at = expires_at;
    entries_.splice(entries_.begin(), entries_, existing->second);
    return;
  }

  while (entries_.size() >= capacity_) {
    const auto& victim = entries_.back();
    index_.erase(victim.entry_key);
    entries_.pop_back();
  }

  entries_.push_front(Entry{
      .entry_key = entry_key,
      .value = std::move(value),
      .expires_at = expires_at,
  });
  index_.emplace(std::move(entry_key), entries_.begin());
}

auto L1Cache::get(std::string_view ns, std::string_view key) -> std::optional<std::string> {
  std::lock_guard<std::mutex> lock{mutex_};
  const EntryKey lookup{std::string{ns}, std::string{key}};
  const auto it = index_.find(lookup);
  if (it == index_.end()) {
    return std::nullopt;
  }
  if (std::chrono::steady_clock::now() >= it->second->expires_at) {
    entries_.erase(it->second);
    index_.erase(it);
    return std::nullopt;
  }
  entries_.splice(entries_.begin(), entries_, it->second);
  return it->second->value;
}

auto L1Cache::invalidate(std::string_view ns, std::string_view key) -> bool {
  std::lock_guard<std::mutex> lock{mutex_};
  const EntryKey lookup{std::string{ns}, std::string{key}};
  const auto it = index_.find(lookup);
  if (it == index_.end()) {
    return false;
  }
  entries_.erase(it->second);
  index_.erase(it);
  return true;
}

auto L1Cache::invalidate_namespace(std::string_view ns) -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  std::size_t removed = 0;
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->entry_key.ns == ns) {
      index_.erase(it->entry_key);
      it = entries_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

void L1Cache::flush_all() {
  std::lock_guard<std::mutex> lock{mutex_};
  entries_.clear();
  index_.clear();
}

auto L1Cache::size() const -> std::size_t {
  std::lock_guard<std::mutex> lock{mutex_};
  return entries_.size();
}

auto L1Cache::capacity() const noexcept -> std::size_t { return capacity_; }

}  // namespace cms::cache
