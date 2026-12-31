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

auto read_readable_file(const EnvironmentLookup& lookup, std::string_view key,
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
  if (::access(value.c_str(), R_OK) != 0) {
    issues.push_back(std::string{key} + " is not readable at " + value);
    return false;
  }
  target = std::move(value);
  return true;
}

auto read_nats_tls_files(const EnvironmentLookup& lookup, NatsConfig& nats,
                         std::vector<std::string>& issues) -> void {
  const auto mtls_ca = lookup("CMS_MTLS_CA_FILE");
  if (!mtls_ca.empty()) {
    if (!is_safe_absolute_path(mtls_ca)) {
      issues.push_back("CMS_MTLS_CA_FILE must be an absolute path without '..'");
    } else if (::access(mtls_ca.c_str(), R_OK) != 0) {
      issues.push_back("CMS_MTLS_CA_FILE is not readable at " + mtls_ca);
    } else {
      nats.ca_file = mtls_ca;
    }
  } else if (auto fallback = lookup("CMS_NATS_CA_FILE"); !fallback.empty()) {
    if (!is_safe_absolute_path(fallback)) {
      issues.push_back("CMS_NATS_CA_FILE must be an absolute path without '..'");
    } else if (::access(fallback.c_str(), R_OK) != 0) {
      issues.push_back("CMS_NATS_CA_FILE is not readable at " + fallback);
    } else {
      nats.ca_file = std::move(fallback);
    }
  } else {
    issues.push_back("CMS_MTLS_CA_FILE is missing (CMS_NATS_CA_FILE fallback is also unset)");
  }
  read_readable_file(lookup, "CMS_MTLS_CERT_FILE", issues, nats.cert_file);
  read_readable_file(lookup, "CMS_MTLS_KEY_FILE", issues, nats.key_file);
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
      .ca_file = lookup("CMS_S3_CA_FILE"),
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

auto read_optional_u32(const EnvironmentLookup& lookup, std::string_view key,
                       std::uint32_t default_value, std::uint32_t min_value,
                       std::uint32_t max_value, std::vector<std::string>& issues) -> std::uint32_t {
  const auto text = lookup(key);
  if (text.empty()) {
    return default_value;
  }
  auto parsed = std::int64_t{0};
  if (!parse_integer(text, parsed) || parsed < static_cast<std::int64_t>(min_value) ||
      parsed > static_cast<std::int64_t>(max_value)) {
    issues.push_back(std::string{key} + " must be an integer in [" + std::to_string(min_value) +
                     ", " + std::to_string(max_value) + "]");
    return default_value;
  }
  return static_cast<std::uint32_t>(parsed);
}

auto read_optional_i64(const EnvironmentLookup& lookup, std::string_view key,
                       std::int64_t default_value, std::int64_t min_value,
                       std::int64_t max_value, std::vector<std::string>& issues) -> std::int64_t {
  const auto text = lookup(key);
  if (text.empty()) {
    return default_value;
  }
  auto parsed = std::int64_t{0};
  if (!parse_integer(text, parsed) || parsed < min_value || parsed > max_value) {
    issues.push_back(std::string{key} + " must be an integer in [" + std::to_string(min_value) +
                     ", " + std::to_string(max_value) + "]");
    return default_value;
  }
  return parsed;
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

auto parse_judge_role(std::string_view text) -> Result<JudgeRole> {
  if (text == "combined") {
    return JudgeRole::combined;
  }
  if (text == "broker") {
    return JudgeRole::broker;
  }
  if (text == "runner") {
    return JudgeRole::runner;
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "CMS_JUDGE_ROLE must be combined, broker, or runner"));
}

auto judge_role_token(JudgeRole role) noexcept -> std::string_view {
  switch (role) {
    case JudgeRole::combined:
      return "combined";
    case JudgeRole::broker:
      return "broker";
    case JudgeRole::runner:
      return "runner";
  }
  return "combined";
}

auto process_environment(std::string_view name) -> std::string {
  auto key = std::string{name};
  const auto* value = std::getenv(key.c_str());
  return value == nullptr ? std::string{} : std::string{value};
}

auto load_runtime_config(const EnvironmentLookup& lookup,
                         std::optional<JudgeRole> role_override,
                         std::uint32_t concurrency_override) -> Result<RuntimeConfig> {
  auto issues = std::vector<std::string>{};

  auto role = JudgeRole::combined;
  if (role_override.has_value()) {
    role = *role_override;
  } else {
    const auto role_text = lookup("CMS_JUDGE_ROLE");
    if (!role_text.empty()) {
      auto parsed_role = parse_judge_role(role_text);
      if (!parsed_role.has_value()) {
        issues.push_back(parsed_role.error().message);
      } else {
        role = *parsed_role;
      }
    }
  }

  auto concurrency = DEFAULT_CONCURRENCY;
  if (concurrency_override > 0) {
    if (concurrency_override > MAX_CONCURRENCY) {
      issues.push_back("CMS_JUDGE_CONCURRENCY must be an integer in [1, " +
                       std::to_string(MAX_CONCURRENCY) + "]");
    } else {
      concurrency = concurrency_override;
    }
  } else {
    concurrency = read_optional_u32(lookup, "CMS_JUDGE_CONCURRENCY", DEFAULT_CONCURRENCY, 1,
                                    MAX_CONCURRENCY, issues);
  }

  const bool needs_bus_and_storage = role == JudgeRole::combined || role == JudgeRole::broker;
  const bool needs_sandbox = role == JudgeRole::combined || role == JudgeRole::runner;

  auto nats = NatsConfig{};
  nats.client_name = std::string{NATS_CLIENT_NAME};
  if (needs_bus_and_storage) {
    const auto nats_url = lookup("CMS_NATS_URL");
    if (nats_url.empty()) {
      issues.push_back("CMS_NATS_URL is missing");
    } else if (auto parsed = parse_nats_url(nats_url, NATS_CLIENT_NAME); !parsed.has_value()) {
      issues.push_back("CMS_NATS_URL: " + parsed.error().message);
    } else {
      nats = std::move(*parsed);
      if (nats.tls) {
        read_nats_tls_files(lookup, nats, issues);
      }
    }
  }

  auto nsjail_config = std::string{};
  auto nsjail_path = std::string{};
  auto cgroup_root = std::string{};
  auto scratch_root = std::string{};
  auto has_deploy = false;
  if (needs_sandbox) {
    has_deploy = read_required_path(lookup, "CMS_JUDGE_NSJAIL_CONFIG", issues, nsjail_config);
    const bool has_nsjail = read_required_path(lookup, "CMS_JUDGE_NSJAIL_PATH", issues, nsjail_path);
    const bool has_cgroup = read_required_path(lookup, "CMS_JUDGE_CGROUP_ROOT", issues, cgroup_root);
    if (has_nsjail) {
      check_nsjail_executable(nsjail_path, issues);
    }
    if (has_cgroup) {
      check_cgroup_root(cgroup_root, issues);
    }
  }
  const bool has_scratch = read_required_path(lookup, "CMS_JUDGE_SCRATCH_ROOT", issues, scratch_root);

  auto handoff_dir = lookup("CMS_JUDGE_HANDOFF_DIR");
  if (handoff_dir.empty() && has_scratch) {
    handoff_dir = (std::filesystem::path{scratch_root} / "handoff").string();
  } else if (!handoff_dir.empty() && !is_safe_absolute_path(handoff_dir)) {
    issues.push_back("CMS_JUDGE_HANDOFF_DIR must be an absolute path without '..'");
  }

  const auto outside_uid = read_optional_u32(
      lookup, "CMS_JUDGE_SANDBOX_UID", nsjail::DEFAULT_SANDBOX_OUTSIDE_UID, 1, 65535, issues);
  const auto outside_gid = read_optional_u32(
      lookup, "CMS_JUDGE_SANDBOX_GID", nsjail::DEFAULT_SANDBOX_OUTSIDE_GID, 1, 65535, issues);
  const auto max_deliver = static_cast<std::int32_t>(
      read_optional_u32(lookup, "CMS_JUDGE_MAX_DELIVER",
                        static_cast<std::uint32_t>(nsjail::DEFAULT_MAX_DELIVER), 1, 20, issues));
  const auto retry_delay_ms = read_optional_i64(
      lookup, "CMS_JUDGE_RETRY_DELAY_MS", nsjail::DEFAULT_RETRY_DELAY_MS, 0,
      nsjail::MAX_RETRY_DELAY_MS, issues);

  auto ack_wait_ms = DEFAULT_ACK_WAIT_MS;
  const bool has_ack = read_ack_wait_ms(lookup, issues, ack_wait_ms);

  auto ready_file = lookup("CMS_JUDGE_READY_FILE");
  if (ready_file.empty()) {
    ready_file = std::string{DEFAULT_READY_FILE};
  }
  if (!is_safe_absolute_path(ready_file)) {
    issues.push_back("CMS_JUDGE_READY_FILE must be an absolute path without '..'");
  }

  auto s3 = needs_bus_and_storage ? read_s3_config(lookup, issues) : S3Config{};

  auto worker = nsjail::WorkerConfig{};
  worker.max_deliver = max_deliver;
  worker.retry_delay_ms = retry_delay_ms;
  worker.outside_uid = outside_uid;
  worker.outside_gid = outside_gid;
  if (needs_sandbox && has_deploy && has_scratch && has_ack) {
    auto loaded = nsjail::load_worker_config(scratch_root, nsjail_config,
                                             ack_wait_ms * NANOSECONDS_PER_MILLISECOND);
    if (!loaded.has_value()) {
      issues.push_back("CMS_JUDGE_NSJAIL_CONFIG: " + loaded.error().message);
    } else {
      worker = std::move(*loaded);
      worker.max_deliver = max_deliver;
      worker.retry_delay_ms = retry_delay_ms;
      worker.outside_uid = outside_uid;
      worker.outside_gid = outside_gid;
    }
  }
  if (!issues.empty()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "invalid judge runtime configuration: " + join_issues(issues)));
  }
  return RuntimeConfig{
      .nats_mode =
          NatsModeConfig{
              .role = role,
              .concurrency = concurrency,
              .nats = std::move(nats),
              .s3 = std::move(s3),
              .nsjail_config_dir = std::move(nsjail_config),
              .nsjail_path = std::move(nsjail_path),
              .cgroup_root = std::move(cgroup_root),
              .scratch_root = std::move(scratch_root),
              .handoff_dir = std::move(handoff_dir),
              .outside_uid = outside_uid,
              .outside_gid = outside_gid,
              .ack_wait_ms = ack_wait_ms,
              .max_deliver = max_deliver,
              .retry_delay_ms = retry_delay_ms,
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
