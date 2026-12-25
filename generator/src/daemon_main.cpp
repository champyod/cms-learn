#include <cms/generate/config.hpp>
#include <cms/generate/daemon.hpp>
#include <cms/generate/transport.hpp>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <cms/error.hpp>

namespace {

constexpr int DAEMON_DONE = 0;
constexpr int DAEMON_FAILED = 1;
constexpr int CONFIG_REFUSED = 2;

auto fail(std::string_view message) -> int {
  std::fprintf(stderr, "cms-generate-daemon: %.*s\n", static_cast<int>(message.size()), message.data());
  return DAEMON_FAILED;
}

auto parse_size(std::string_view name, std::string_view text, std::size_t& into) -> bool {
  auto value = std::size_t{0};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return false;
  }
  (void)name;
  into = value;
  return true;
}

struct DaemonConfig {
  std::string worker_path;
  std::size_t max_concurrent{0};
  std::size_t max_concurrent_per_org{0};
  std::size_t max_llm_calls_per_org{0};
  std::size_t db_max_connections{0};
  std::chrono::milliseconds cancel_grace{cms::generate::DEFAULT_CANCEL_GRACE};
};

auto read_daemon_config(const std::function<std::string(std::string_view)>& lookup)
    -> cms::Result<DaemonConfig> {
  auto config = DaemonConfig{};
  auto missing = std::string{};
  const auto add_missing = [&missing](std::string_view name) {
    if (!missing.empty()) {
      missing += ", ";
    }
    missing += name;
  };
  config.worker_path = lookup("CMSLEARN_GENERATOR_WORKER");
  if (config.worker_path.empty()) {
    add_missing("CMSLEARN_GENERATOR_WORKER");
  }
  const auto max_concurrent = lookup("CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS");
  const auto max_org = lookup("CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG");
  if (max_concurrent.empty()) {
    add_missing("CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS");
  }
  if (max_org.empty()) {
    add_missing("CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG");
  }
  if (!missing.empty()) {
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument,
                                            "the generator daemon is missing its configuration: " + missing));
  }
  if (!parse_size("CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS", max_concurrent, config.max_concurrent) ||
      !parse_size("CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG", max_org, config.max_concurrent_per_org)) {
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument,
                                            "the generator daemon's quota limits must be whole numbers"));
  }
  if (config.max_concurrent == 0 || config.max_concurrent_per_org == 0) {
    return std::unexpected(cms::Error::make(
        cms::ErrorCode::invalid_argument,
        "CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS and CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG must be positive "
        "whole numbers; zero is never unlimited"));
  }
  const auto max_budget = cms::generate::read_llm_budget_cap(lookup);
  if (!max_budget) {
    return std::unexpected(max_budget.error());
  }
  config.max_llm_calls_per_org = *max_budget;
  const auto db_max = cms::generate::read_db_max_connections(lookup);
  if (!db_max) {
    return std::unexpected(db_max.error());
  }
  config.db_max_connections = *db_max;
  const auto grace = lookup("CMSLEARN_GENERATOR_CANCEL_GRACE_MS");
  if (!grace.empty()) {
    auto value = std::size_t{0};
    if (!parse_size("CMSLEARN_GENERATOR_CANCEL_GRACE_MS", grace, value)) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument,
                                              "CMSLEARN_GENERATOR_CANCEL_GRACE_MS must be a whole number"));
    }
    config.cancel_grace = std::chrono::milliseconds{value};
  }
  return config;
}

auto run(const cms::generate::ModelConfig& model_config, const DaemonConfig& config) -> int {
  const auto control = cms::generate::make_control_client(model_config);
  if (!control) {
    return fail(control.error().message);
  }
  const auto bank = cms::generate::make_bank_client(model_config);
  if (!bank) {
    return fail(bank.error().message);
  }
  auto state = cms::generate::SqlJobStateStore::open(model_config.database_url,
                                                     config.db_max_connections);
  if (!state) {
    if (state.error().code == cms::ErrorCode::unavailable) {
      return fail("the database named by CMSLEARN_DATABASE_URL did not answer");
    }
    return fail(state.error().message);
  }
  const auto transport = cms::generate::make_generator_transport(model_config);
  if (!transport) {
    return fail(transport.error().message);
  }
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = {config.worker_path},
      .cancel_grace = config.cancel_grace,
      .poll_interval = std::chrono::milliseconds{50},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = config.max_concurrent,
                                          .max_concurrent_jobs_per_org = config.max_concurrent_per_org,
                                          .max_llm_calls_per_org = config.max_llm_calls_per_org}};
  auto daemon = cms::generate::GeneratorDaemon{**transport, **bank, *state, std::move(limits)};
  const auto report = daemon.run();
  if (!report) {
    return fail(report.error().message);
  }
  return DAEMON_DONE;
}

}  // namespace

auto main(int argc, char** argv) -> int {
  (void)argc;
  (void)argv;
  try {
    const auto lookup = cms::generate::environment_lookup();
    const auto model_config = cms::generate::read_model_config(lookup);
    if (!model_config) {
      std::fprintf(stderr, "cms-generate-daemon: %s\n", model_config.error().message.c_str());
      return CONFIG_REFUSED;
    }
    const auto daemon_config = read_daemon_config(lookup);
    if (!daemon_config) {
      std::fprintf(stderr, "cms-generate-daemon: %s\n", daemon_config.error().message.c_str());
      return CONFIG_REFUSED;
    }
    if (model_config->nats_url.empty()) {
      std::fprintf(stderr, "cms-generate-daemon: CMSLEARN_NATS_URL names no service endpoint\n");
      return CONFIG_REFUSED;
    }
    return run(*model_config, *daemon_config);
  } catch (const std::exception& error) {
    return fail(error.what());
  }
}
