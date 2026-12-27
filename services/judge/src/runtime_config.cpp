#include <cms/judge/runtime_config.hpp>

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <unistd.h>

namespace cms::judge::runtime {
namespace {

constexpr std::string_view DEFAULT_S3_REGION = "us-east-1";
constexpr std::int64_t DEFAULT_ACK_WAIT_MS = 180'000;
constexpr std::int32_t DEFAULT_S3_DEADLINE_SECONDS = 30;
constexpr std::int64_t NANOSECONDS_PER_MILLISECOND = 1'000'000;

auto is_safe_absolute_path(std::string_view path) noexcept -> bool {
  return !path.empty() && path.front() == '/' && path.find('\0') == std::string_view::npos &&
         path.find("..") == std::string_view::npos;
}

auto read_required_path(const EnvironmentLookup& lookup, std::string_view key,
                        std::vector<std::string>& issues, std::string& target) -> bool {
  auto value = lookup(key);
  if (value.empty()) {
    issues.push_back(std::string{key} + " is missing");
    return false;
  }
  if (!is_safe_absolute_path(value)) {
    issues.push_back(std::string{key} + " must be an absolute path without '..'");
    return false;
  }
  target = std::move(value);
  return true;
}

auto parse_integer(std::string_view text, std::int64_t& out) -> bool {
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  return ec == std::errc{} && ptr == text.data() + text.size();
}

auto read_ack_wait_ms(const EnvironmentLookup& lookup, std::vector<std::string>& issues,
                      std::int64_t& out) -> bool {
  const auto text = lookup("CMS_JUDGE_ACK_WAIT_MS");
  if (text.empty()) {
    issues.push_back("CMS_JUDGE_ACK_WAIT_MS is missing");
    return false;
  }
  auto value = std::int64_t{0};
  if (!parse_integer(text, value) || value < 1) {
    issues.push_back("CMS_JUDGE_ACK_WAIT_MS must be an integer >= 1");
    return false;
  }
  out = value;
  return true;
}

auto read_s3_config(const EnvironmentLookup& lookup, std::vector<std::string>& issues) -> S3Config {
  auto config = S3Config{
      .endpoint = lookup("CMS_S3_ENDPOINT"),
      .region = lookup("CMS_S3_REGION"),
      .access_key_id = lookup("AWS_ACCESS_KEY_ID"),
      .secret_access_key = lookup("AWS_SECRET_ACCESS_KEY"),
      .deadline_seconds = DEFAULT_S3_DEADLINE_SECONDS,
  };
  if (config.region.empty()) {
    config.region = std::string{DEFAULT_S3_REGION};
  }
  const auto deadline_text = lookup("CMS_S3_DEADLINE_SECONDS");
  if (!deadline_text.empty()) {
    auto parsed = std::int64_t{0};
    if (!parse_integer(deadline_text, parsed) || parsed < 1 || parsed > 3600) {
      issues.push_back("CMS_S3_DEADLINE_SECONDS must be an integer in [1, 3600]");
    } else {
      config.deadline_seconds = static_cast<std::int32_t>(parsed);
    }
  }
  if (auto valid = validate_s3_config(config); !valid.has_value()) {
    issues.push_back(valid.error().message);
  }
  return config;
}

auto check_nsjail_executable(const std::string& nsjail_path, std::vector<std::string>& issues) -> void {
  if (::access(nsjail_path.c_str(), X_OK) != 0) {
    issues.push_back("CMS_JUDGE_NSJAIL_PATH is not executable at " + nsjail_path);
  }
}

auto check_cgroup_root(const std::string& cgroup_root, std::vector<std::string>& issues) -> void {
  auto error = std::error_code{};
  if (!std::filesystem::is_directory(cgroup_root, error) || error) {
    issues.push_back("CMS_JUDGE_CGROUP_ROOT is not an existing directory at " + cgroup_root);
  }
}

auto join_issues(const std::vector<std::string>& issues) -> std::string {
  auto message = std::string{};
  for (std::size_t index = 0; index < issues.size(); ++index) {
    if (index > 0) {
      message += "; ";
    }
    message += issues[index];
  }
  return message;
}

}  // namespace

auto process_environment(std::string_view name) -> std::string {
  auto key = std::string{name};
  const auto* value = std::getenv(key.c_str());
  return value == nullptr ? std::string{} : std::string{value};
}

auto load_runtime_config(const EnvironmentLookup& lookup) -> Result<RuntimeConfig> {
  auto issues = std::vector<std::string>{};
  auto nats = NatsConfig{};
  nats.client_name = std::string{NATS_CLIENT_NAME};
  const auto nats_url = lookup("CMS_NATS_URL");
  if (nats_url.empty()) {
    issues.push_back("CMS_NATS_URL is missing");
  } else if (auto parsed = parse_nats_url(nats_url, NATS_CLIENT_NAME); !parsed.has_value()) {
    issues.push_back("CMS_NATS_URL: " + parsed.error().message);
  } else {
    nats = std::move(*parsed);
  }

  auto nsjail_config = std::string{};
  auto nsjail_path = std::string{};
  auto cgroup_root = std::string{};
  auto scratch_root = std::string{};
  const bool has_deploy = read_required_path(lookup, "CMS_JUDGE_NSJAIL_CONFIG", issues, nsjail_config);
  const bool has_nsjail = read_required_path(lookup, "CMS_JUDGE_NSJAIL_PATH", issues, nsjail_path);
  const bool has_cgroup = read_required_path(lookup, "CMS_JUDGE_CGROUP_ROOT", issues, cgroup_root);
  const bool has_scratch = read_required_path(lookup, "CMS_JUDGE_SCRATCH_ROOT", issues, scratch_root);
  if (has_nsjail) {
    check_nsjail_executable(nsjail_path, issues);
  }
  if (has_cgroup) {
    check_cgroup_root(cgroup_root, issues);
  }

  auto ack_wait_ms = DEFAULT_ACK_WAIT_MS;
  const bool has_ack = read_ack_wait_ms(lookup, issues, ack_wait_ms);

  auto ready_file = lookup("CMS_JUDGE_READY_FILE");
  if (ready_file.empty()) {
    ready_file = std::string{DEFAULT_READY_FILE};
  }
  if (!is_safe_absolute_path(ready_file)) {
    issues.push_back("CMS_JUDGE_READY_FILE must be an absolute path without '..'");
  }

  auto s3 = read_s3_config(lookup, issues);

  auto worker = nsjail::WorkerConfig{};
  if (has_deploy && has_scratch && has_ack) {
    auto loaded = nsjail::load_worker_config(scratch_root, nsjail_config,
                                             ack_wait_ms * NANOSECONDS_PER_MILLISECOND);
    if (!loaded.has_value()) {
      issues.push_back("CMS_JUDGE_NSJAIL_CONFIG: " + loaded.error().message);
    } else {
      worker = std::move(*loaded);
    }
  }
  if (!issues.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "invalid judge runtime configuration: " + join_issues(issues)));
  }
  return RuntimeConfig{
      .nats_mode =
          NatsModeConfig{
              .nats = std::move(nats),
              .s3 = std::move(s3),
              .nsjail_config_dir = std::move(nsjail_config),
              .nsjail_path = std::move(nsjail_path),
              .cgroup_root = std::move(cgroup_root),
              .scratch_root = std::move(scratch_root),
              .ack_wait_ms = ack_wait_ms,
              .ready_file = std::move(ready_file),
          },
      .worker = std::move(worker),
  };
}

auto write_ready_file(const std::string& path) -> Result<void> {
  auto error = std::error_code{};
  const auto target = std::filesystem::path{path};
  std::filesystem::create_directories(target.parent_path(), error);
  if (error) {
    return std::unexpected(Error::make(ErrorCode::internal,
                                       "cannot create ready file directory: " + error.message()));
  }
  const auto temporary = std::filesystem::path{path + ".tmp"};
  {
    auto output = std::ofstream{temporary, std::ios::binary | std::ios::trunc};
    if (!output) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "cannot open ready file for writing: " + path));
    }
    output << "ready\n";
    output.flush();
    if (!output) {
      return std::unexpected(
          Error::make(ErrorCode::internal, "cannot write ready file: " + path));
    }
  }
  std::filesystem::rename(temporary, target, error);
  if (error) {
    auto cleanup = std::error_code{};
    std::filesystem::remove(temporary, cleanup);
    return std::unexpected(
        Error::make(ErrorCode::internal, "cannot publish ready file: " + error.message()));
  }
  return {};
}

void remove_ready_file(const std::string& path) {
  auto error = std::error_code{};
  std::filesystem::remove(path, error);
}

}  // namespace cms::judge::runtime
