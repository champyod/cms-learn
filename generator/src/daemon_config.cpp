#include <cms/generate/daemon_config.hpp>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace cms::generate {
namespace {

auto parse_size(std::string_view name, std::string_view text, std::size_t& into) -> bool {
  auto value = std::size_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    (void)name;
    return false;
  }
  into = value;
  return true;
}

auto ready_file_from(const std::function<std::string(std::string_view)>& lookup) -> std::string {
  auto configured = lookup("CMS_GENERATOR_READY_FILE");
  if (configured.empty()) {
    configured = lookup("CMSLEARN_GENERATOR_READY_FILE");
  }
  return configured.empty() ? std::string{DEFAULT_READY_FILE} : configured;
}

auto pick(const std::function<std::string(std::string_view)>& lookup, std::string_view variable,
          std::string_view legacy) -> std::string {
  auto value = lookup(variable);
  if (value.empty() && !legacy.empty()) {
    value = lookup(legacy);
  }
  return value;
}

}  // namespace

auto validate_worker_executable(std::string_view path) -> Result<void> {
  const auto text = std::string{path};
  struct stat status {};
  if (::stat(text.c_str(), &status) != 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "CMS_GENERATOR_WORKER \"" + text + "\" does not exist: " + std::strerror(errno)));
  }
  if (!S_ISREG(status.st_mode)) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "CMS_GENERATOR_WORKER \"" + text + "\" is not a regular file"));
  }
  if (::access(text.c_str(), X_OK) != 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "CMS_GENERATOR_WORKER \"" + text + "\" is not executable: " + std::strerror(errno)));
  }
  return {};
}

auto read_daemon_config(const std::function<std::string(std::string_view)>& lookup)
    -> Result<DaemonConfig> {
  auto config = DaemonConfig{};
  auto missing = std::string{};
  const auto add_missing = [&missing](std::string_view name) {
    if (!missing.empty()) {
      missing += ", ";
    }
    missing += name;
  };
  config.worker_path = pick(lookup, "CMS_GENERATOR_WORKER", "CMSLEARN_GENERATOR_WORKER");
  if (config.worker_path.empty()) {
    add_missing("CMS_GENERATOR_WORKER");
  }
  const auto max_concurrent =
      pick(lookup, "CMS_GENERATOR_MAX_CONCURRENT_JOBS", "CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS");
  const auto max_org =
      pick(lookup, "CMS_GENERATOR_MAX_CONCURRENT_PER_ORG", "CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG");
  if (max_concurrent.empty()) {
    add_missing("CMS_GENERATOR_MAX_CONCURRENT_JOBS");
  }
  if (max_org.empty()) {
    add_missing("CMS_GENERATOR_MAX_CONCURRENT_PER_ORG");
  }
  if (!missing.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the generator daemon is missing its configuration: " + missing));
  }
  if (!parse_size("CMS_GENERATOR_MAX_CONCURRENT_JOBS", max_concurrent, config.max_concurrent) ||
      !parse_size("CMS_GENERATOR_MAX_CONCURRENT_PER_ORG", max_org, config.max_concurrent_per_org)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the generator daemon's quota limits must be whole numbers"));
  }
  if (config.max_concurrent == 0 || config.max_concurrent_per_org == 0) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "CMS_GENERATOR_MAX_CONCURRENT_JOBS and CMS_GENERATOR_MAX_CONCURRENT_PER_ORG must be positive "
        "whole numbers; zero is never unlimited"));
  }
  const auto max_budget = read_llm_budget_cap(lookup);
  if (!max_budget) {
    return std::unexpected(max_budget.error());
  }
  config.max_llm_calls_per_org = *max_budget;
  const auto db_max = read_db_max_connections(lookup);
  if (!db_max) {
    return std::unexpected(db_max.error());
  }
  config.db_max_connections = *db_max;
  const auto grace = pick(lookup, "CMS_GENERATOR_CANCEL_GRACE_MS", "CMSLEARN_GENERATOR_CANCEL_GRACE_MS");
  if (!grace.empty()) {
    auto value = std::size_t{0};
    if (!parse_size("CMS_GENERATOR_CANCEL_GRACE_MS", grace, value)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "CMS_GENERATOR_CANCEL_GRACE_MS must be a whole number"));
    }
    config.cancel_grace = std::chrono::milliseconds{value};
  }
  config.ready_file = ready_file_from(lookup);
  if (auto executable = validate_worker_executable(config.worker_path); !executable) {
    return std::unexpected(executable.error());
  }
  return config;
}

auto write_ready_marker(std::string_view path) -> Result<void> {
  const auto text = std::string{path};
  const auto fd = ::open(text.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    return std::unexpected(Error::make(
        ErrorCode::internal,
        "the generator ready marker \"" + text + "\" cannot be written: " + std::strerror(errno)));
  }
  constexpr std::string_view READY = "ready\n";
  const auto written = ::write(fd, READY.data(), READY.size());
  const auto saved_errno = errno;
  (void)::close(fd);
  if (written != static_cast<ssize_t>(READY.size())) {
    return std::unexpected(Error::make(
        ErrorCode::internal,
        "the generator ready marker \"" + text + "\" cannot be written: " + std::strerror(saved_errno)));
  }
  return {};
}

auto remove_ready_marker(std::string_view path) -> Result<void> {
  const auto text = std::string{path};
  if (::unlink(text.c_str()) == 0 || errno == ENOENT) {
    return {};
  }
  return std::unexpected(Error::make(
      ErrorCode::internal,
      "the generator ready marker \"" + text + "\" cannot be removed: " + std::strerror(errno)));
}

}  // namespace cms::generate
