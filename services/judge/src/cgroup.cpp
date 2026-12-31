#include <cms/judge/cgroup.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {
namespace {

constexpr std::uint32_t CPU_PERIOD_USEC = 100'000;

auto parse_counter(std::string_view text) -> Result<std::uint64_t> {
  if (text.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "empty counter value"));
  }
  auto value = std::uint64_t{0};
  const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
  if (converted.ec != std::errc{} || converted.ptr != text.data() + text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "counter is not an unsigned integer"));
  }
  return value;
}

auto read_text_file(const std::filesystem::path& path) -> Result<std::string> {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    return std::unexpected(Error::make(ErrorCode::not_found, "cgroup file cannot be opened: " + path.string()));
  }
  auto text = std::string{};
  auto buffer = std::array<char, 4096>{};
  while (stream) {
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = stream.gcount();
    if (count > 0) {
      text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    if (text.size() > 1024U * 1024U) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "cgroup file exceeds 1 MiB"));
    }
  }
  return text;
}

auto write_text_file(const std::filesystem::path& path, std::string_view text) -> Result<void> {
  auto stream = std::ofstream{path, std::ios::binary | std::ios::trunc};
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot write cgroup file: " + path.string()));
  }
  stream.write(text.data(), static_cast<std::streamsize>(text.size()));
  stream.flush();
  if (!stream) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cgroup write failed: " + path.string()));
  }
  return {};
}

auto trim_ascii(std::string_view text) noexcept -> std::string_view {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
                           text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

auto for_each_counter_line(
    std::string_view text,
    const std::function<Result<void>(std::string_view, std::string_view)>& handle) -> Result<void> {
  auto start = std::size_t{0};
  while (start < text.size()) {
    const auto newline = text.find('\n', start);
    const auto end = newline == std::string_view::npos ? text.size() : newline;
    const auto line = trim_ascii(text.substr(start, end - start));
    if (!line.empty()) {
      const auto separator = line.find_first_of(" \t");
      if (separator == std::string_view::npos) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "cgroup line has no value: " + std::string{line}));
      }
      auto handled = handle(trim_ascii(line.substr(0, separator)), trim_ascii(line.substr(separator + 1)));
      if (!handled.has_value()) {
        return std::unexpected(handled.error());
      }
    }
    if (newline == std::string_view::npos) {
      break;
    }
    start = newline + 1;
  }
  return {};
}

}  // namespace

auto parse_cpu_stat(std::string_view text) -> Result<CpuStat> {
  auto stat = CpuStat{};
  auto saw_usage = false;
  auto step = for_each_counter_line(
      text, [&stat, &saw_usage](std::string_view key, std::string_view value) -> Result<void> {
        auto parsed = parse_counter(value);
        if (!parsed.has_value()) {
          return std::unexpected(parsed.error());
        }
        const auto counter = *parsed;
        if (key == "usage_usec") {
          stat.usage_usec = counter;
          saw_usage = true;
        } else if (key == "user_usec") {
          stat.user_usec = counter;
        } else if (key == "system_usec") {
          stat.system_usec = counter;
        } else if (key == "throttled_usec") {
          stat.throttled_usec = counter;
        } else if (key == "nr_periods") {
          stat.nr_periods = counter;
        } else if (key == "nr_throttled") {
          stat.nr_throttled = counter;
        }
        return {};
      });
  if (!step.has_value()) {
    return std::unexpected(step.error());
  }
  if (!saw_usage) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cpu.stat is missing usage_usec"));
  }
  return stat;
}

auto parse_memory_peak(std::string_view text) -> Result<std::uint64_t> {
  return parse_counter(trim_ascii(text));
}

auto parse_memory_events(std::string_view text) -> Result<MemoryEvents> {
  auto events = MemoryEvents{};
  auto step = for_each_counter_line(
      text, [&events](std::string_view key, std::string_view value) -> Result<void> {
        auto parsed = parse_counter(value);
        if (!parsed.has_value()) {
          return std::unexpected(parsed.error());
        }
        events.counts.emplace(std::string{key}, *parsed);
        return {};
      });
  if (!step.has_value()) {
    return std::unexpected(step.error());
  }
  if (!events.counts.contains("max") || !events.counts.contains("oom_kill")) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "memory.events is missing max or oom_kill"));
  }
  return events;
}

auto summarize_memory_events(const MemoryEvents& events) -> std::string {
  constexpr std::array<std::string_view, 6> KNOWN{"low",  "high", "max",
                                                  "oom",  "oom_kill", "oom_group_kill"};
  auto out = std::string{};
  auto append = [&out](std::string_view key, std::uint64_t value) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out += key;
    out.push_back('=');
    out += std::to_string(value);
  };
  for (const auto key : KNOWN) {
    const auto found = events.counts.find(std::string{key});
    if (found != events.counts.end()) {
      append(key, found->second);
    }
  }
  for (const auto& [key, value] : events.counts) {
    const auto known = std::find(KNOWN.begin(), KNOWN.end(), std::string_view{key}) != KNOWN.end();
    if (!known) {
      append(key, value);
    }
  }
  return out;
}

CgroupV2::CgroupV2(std::filesystem::path directory) noexcept
    : directory_(std::move(directory)) {}

CgroupV2::CgroupV2(CgroupV2&& other) noexcept
    : directory_(std::move(other.directory_)), owned_(other.owned_) {
  other.owned_ = false;
}

auto CgroupV2::operator=(CgroupV2&& other) noexcept -> CgroupV2& {
  if (this != &other) {
    if (owned_) {
      auto error = std::error_code{};
      std::filesystem::remove_all(directory_, error);
    }
    directory_ = std::move(other.directory_);
    owned_ = other.owned_;
    other.owned_ = false;
  }
  return *this;
}

CgroupV2::~CgroupV2() {
  if (owned_ && !directory_.empty()) {
    auto error = std::error_code{};
    std::filesystem::remove_all(directory_, error);
  }
}

auto CgroupV2::create(const std::filesystem::path& root, std::string_view job_id,
                      std::uint64_t memory_limit_bytes, std::uint32_t cpu_quota_percent,
                      std::uint32_t pids_max) -> Result<CgroupV2> {
  if (auto valid = wire::validate_job_id(job_id); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  if (memory_limit_bytes == 0 || pids_max == 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cgroup limits must be positive"));
  }
  if (cpu_quota_percent == 0 || cpu_quota_percent > 100) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cpu_quota_percent must be in 1..100"));
  }
  auto error = std::error_code{};
  if (!std::filesystem::is_directory(root, error)) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "cgroup v2 root is not a directory: " + root.string()));
  }
  const auto directory = root / std::string{job_id};
  if (std::filesystem::exists(directory, error)) {
    auto stale = std::error_code{};
    std::filesystem::remove_all(directory, stale);
    if (stale) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                         "cannot remove stale cgroup directory: " + directory.string() +
                                             ": " + stale.message()));
    }
  }
  error.clear();
  if (!std::filesystem::create_directory(directory, error)) {
    return std::unexpected(Error::make(ErrorCode::unavailable,
                                       "cannot create cgroup directory: " + directory.string() +
                                           (error ? ": " + error.message() : "")));
  }
  auto handle = CgroupV2{directory};
  auto failure = [&directory](const Error& cause) -> Result<CgroupV2> {
    auto cleanup = std::error_code{};
    std::filesystem::remove_all(directory, cleanup);
    return std::unexpected(cause);
  };
  const std::array<std::pair<std::string, std::string>, 4> files{{
      {"memory.max", std::to_string(memory_limit_bytes)},
      {"memory.swap.max", "0"},
      {"pids.max", std::to_string(pids_max)},
      {"cpu.max", std::to_string(static_cast<std::uint64_t>(cpu_quota_percent) * 1000ULL) + " " +
                      std::to_string(CPU_PERIOD_USEC)},
  }};
  for (const auto& [name, value] : files) {
    auto written = write_text_file(directory / name, value + "\n");
    if (!written.has_value()) {
      return failure(written.error());
    }
  }
  return handle;
}

auto CgroupV2::path() const noexcept -> const std::filesystem::path& {
  return directory_;
}

auto CgroupV2::attach_process(std::int32_t pid) const -> Result<void> {
  if (!owned_ || directory_.empty()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "cannot attach process to inactive cgroup"));
  }
  if (pid <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cgroup process id must be positive"));
  }
  return write_text_file(directory_ / "cgroup.procs", std::to_string(pid) + "\n");
}

auto CgroupV2::read_accounting() const -> Result<CgroupAccounting> {
  auto cpu_text = read_text_file(directory_ / "cpu.stat");
  auto peak_text = read_text_file(directory_ / "memory.peak");
  auto events_text = read_text_file(directory_ / "memory.events");
  if (!cpu_text.has_value()) {
    return std::unexpected(cpu_text.error());
  }
  if (!peak_text.has_value()) {
    return std::unexpected(peak_text.error());
  }
  if (!events_text.has_value()) {
    return std::unexpected(events_text.error());
  }
  auto cpu = parse_cpu_stat(*cpu_text);
  auto peak = parse_memory_peak(*peak_text);
  auto events = parse_memory_events(*events_text);
  if (!cpu.has_value()) {
    return std::unexpected(cpu.error());
  }
  if (!peak.has_value()) {
    return std::unexpected(peak.error());
  }
  if (!events.has_value()) {
    return std::unexpected(events.error());
  }
  return CgroupAccounting{.cpu = *cpu, .memory_peak_bytes = *peak, .memory_events = std::move(*events)};
}

auto CgroupV2::remove() -> Result<void> {
  if (!owned_) {
    return {};
  }
  auto error = std::error_code{};
  std::filesystem::remove_all(directory_, error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot remove cgroup directory: " + error.message()));
  }
  owned_ = false;
  return {};
}

}  // namespace cms::judge::nsjail
