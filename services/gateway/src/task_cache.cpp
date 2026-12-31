#include <cms/gateway/task_cache.hpp>

#include <charconv>
#include <string>
#include <string_view>
#include <utility>

namespace cms::gateway {

TaskMetadataCache::TaskMetadataCache(Store store, std::chrono::seconds ttl)
    : store_(std::move(store)), ttl_(ttl) {}

std::string TaskMetadataCache::encode(const TaskMetadata& metadata) {
  return metadata.task_id + "|" + std::to_string(metadata.task_version);
}

std::optional<TaskMetadata> TaskMetadataCache::decode(std::string_view value) {
  const std::size_t separator = value.rfind('|');
  if (separator == std::string_view::npos || separator == 0 || separator + 1 >= value.size()) {
    return std::nullopt;
  }
  int version = 0;
  const std::string_view version_text = value.substr(separator + 1);
  const auto [ptr, error] = std::from_chars(version_text.data(),
                                            version_text.data() + version_text.size(), version);
  if (error != std::errc{} || ptr != version_text.data() + version_text.size() || version <= 0) {
    return std::nullopt;
  }
  TaskMetadata metadata;
  metadata.task_id = std::string(value.substr(0, separator));
  metadata.task_version = version;
  return metadata;
}

std::optional<TaskMetadata> TaskMetadataCache::find(std::string_view slug) const {
  if (!store_.get || slug.empty()) {
    return std::nullopt;
  }
  auto cached = store_.get(NAMESPACE, slug);
  if (!cached.has_value() || !cached->has_value()) {
    return std::nullopt;
  }
  return decode(**cached);
}

void TaskMetadataCache::remember(std::string_view slug, const TaskMetadata& metadata) const {
  if (!store_.put || slug.empty() || metadata.task_id.empty() || metadata.task_version <= 0) {
    return;
  }
  static_cast<void>(store_.put(NAMESPACE, slug, encode(metadata), ttl_));
}

void TaskMetadataCache::invalidate(std::string_view slug) const {
  if (!store_.invalidate || slug.empty()) {
    return;
  }
  static_cast<void>(store_.invalidate(NAMESPACE, slug));
}

void TaskMetadataCache::invalidate_all() const {
  if (!store_.invalidate_namespace) {
    return;
  }
  static_cast<void>(store_.invalidate_namespace(NAMESPACE));
}

}  // namespace cms::gateway
