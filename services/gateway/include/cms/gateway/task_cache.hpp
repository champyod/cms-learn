#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::gateway {

/// @brief Immutable identity of one published task revision used for grading metadata.
struct TaskMetadata {
  std::string task_id;
  int task_version{0};
};

/// @brief Tiered cache binding for immutable (task_id, task_version) grading metadata.
class TaskMetadataCache {
 public:
  using Getter = std::function<Result<std::optional<std::string>>(std::string_view ns,
                                                                 std::string_view key)>;
  using Putter = std::function<Result<void>(std::string_view ns, std::string_view key,
                                            std::string_view value, std::chrono::seconds ttl)>;
  using Invalidator = std::function<Result<bool>(std::string_view ns, std::string_view key)>;
  using NamespaceInvalidator = std::function<Result<std::size_t>(std::string_view ns)>;

  struct Store {
    Getter get;
    Putter put;
    Invalidator invalidate;
    NamespaceInvalidator invalidate_namespace;
  };

  static constexpr std::string_view NAMESPACE = "bank.task";

  explicit TaskMetadataCache(Store store, std::chrono::seconds ttl = std::chrono::seconds{300});

  /// @brief Looks up cached metadata for a task slug; cache errors degrade to a miss.
  [[nodiscard]] std::optional<TaskMetadata> find(std::string_view slug) const;

  /// @brief Stores metadata for a task slug; cache write failures are ignored.
  void remember(std::string_view slug, const TaskMetadata& metadata) const;

  /// @brief Removes one cached task metadata entry.
  void invalidate(std::string_view slug) const;

  /// @brief Removes every cached task metadata entry.
  void invalidate_all() const;

  [[nodiscard]] static std::string encode(const TaskMetadata& metadata);
  [[nodiscard]] static std::optional<TaskMetadata> decode(std::string_view value);

 private:
  Store store_;
  std::chrono::seconds ttl_;
};

}  // namespace cms::gateway
