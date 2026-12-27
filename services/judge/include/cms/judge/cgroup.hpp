#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace cms::judge::nsjail {

/// @brief Parsed `cpu.stat` counters in microseconds.
struct CpuStat {
  std::uint64_t usage_usec{0};
  std::uint64_t user_usec{0};
  std::uint64_t system_usec{0};
  std::uint64_t throttled_usec{0};
  std::uint64_t nr_periods{0};
  std::uint64_t nr_throttled{0};
};

/// @brief Parsed `memory.events` counters.
struct MemoryEvents {
  std::map<std::string, std::uint64_t> counts;
};

/// @brief Accounting read from a cgroup v2 directory after a phase.
struct CgroupAccounting {
  CpuStat cpu;
  std::uint64_t memory_peak_bytes{0};
  MemoryEvents memory_events;
};

/// @brief Parses `cpu.stat` (`usage_usec`, `user_usec`, `system_usec`, `throttled_usec`, `nr_periods`, `nr_throttled`).
/// @param text File contents.
/// @return Counters or `invalid_argument` on a malformed line; `usage_usec` is required.
[[nodiscard]] auto parse_cpu_stat(std::string_view text) -> Result<CpuStat>;

/// @brief Parses `memory.peak` as one unsigned decimal byte count.
/// @param text File contents.
/// @return Peak bytes or `invalid_argument`.
[[nodiscard]] auto parse_memory_peak(std::string_view text) -> Result<std::uint64_t>;

/// @brief Parses `memory.events` key/value counters.
/// @param text File contents.
/// @return Events or `invalid_argument`; `max` and `oom_kill` are required.
[[nodiscard]] auto parse_memory_events(std::string_view text) -> Result<MemoryEvents>;

/// @brief Formats the memory event counters into the `cgroup_events_summary` event field.
/// @param events Parsed counters.
/// @return Space-separated `key=value` pairs with known keys first in fixed order.
[[nodiscard]] auto summarize_memory_events(const MemoryEvents& events) -> std::string;

/// @brief A per-job cgroup v2 child created under the delegated cgroup root.
class CgroupV2 {
 public:
  /// @brief Creates `root/<job_id>` and writes memory, pids, and cpu limits.
  /// @param root Delegated cgroup v2 root directory.
  /// @param job_id Validated token used as the child directory name.
  /// @param memory_limit_bytes Value written to `memory.max`.
  /// @param cpu_quota_percent CPU allowance in percent of one core (1..100).
  /// @param pids_max Value written to `pids.max`.
  /// @return Handle or an error; a partially created directory is removed on failure.
  [[nodiscard]] static auto create(const std::filesystem::path& root, std::string_view job_id,
                                   std::uint64_t memory_limit_bytes,
                                   std::uint32_t cpu_quota_percent,
                                   std::uint32_t pids_max) -> Result<CgroupV2>;

  CgroupV2(const CgroupV2&) = delete;
  auto operator=(const CgroupV2&) -> CgroupV2& = delete;
  CgroupV2(CgroupV2&& other) noexcept;
  auto operator=(CgroupV2&& other) noexcept -> CgroupV2&;
  ~CgroupV2();

  /// @brief Returns the child cgroup directory.
  /// @return Directory path.
  [[nodiscard]] auto path() const noexcept -> const std::filesystem::path&;

  /// @brief Moves a forked process ID into this cgroup by writing `cgroup.procs`.
  /// @param pid Positive process identifier.
  /// @return Success or an error if `pid` is invalid or `cgroup.procs` cannot be written.
  [[nodiscard]] auto attach_process(std::int32_t pid) const -> Result<void>;

  /// @brief Reads `cpu.stat`, `memory.peak`, and `memory.events` from the cgroup directory.
  /// @return Accounting or `not_found`/`invalid_argument` on a missing or malformed file.
  [[nodiscard]] auto read_accounting() const -> Result<CgroupAccounting>;

  /// @brief Removes the child cgroup directory; safe to call more than once.
  /// @return Success or an error from the filesystem.
  [[nodiscard]] auto remove() -> Result<void>;

 private:
  explicit CgroupV2(std::filesystem::path directory) noexcept;

  std::filesystem::path directory_;
  bool owned_{true};
};

}  // namespace cms::judge::nsjail
