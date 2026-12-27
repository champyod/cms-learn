#include <cms/generate/config.hpp>
#include <cms/generate/daemon.hpp>
#include <cms/generate/daemon_config.hpp>
#include <cms/generate/transport.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include <cms/error.hpp>

namespace {

constexpr int DAEMON_DONE = 0;
constexpr int DAEMON_FAILED = 1;
constexpr int CONFIG_REFUSED = 2;
constexpr auto SHUTDOWN_POLL = std::chrono::milliseconds{25};

volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int) { g_stop = 1; }

auto fail(std::string_view message) -> int {
  std::fprintf(stderr, "cms-generate-daemon: %.*s\n", static_cast<int>(message.size()), message.data());
  return DAEMON_FAILED;
}

auto run(const cms::generate::ModelConfig& model_config, const cms::generate::DaemonConfig& config) -> int {
  if (auto removed = cms::generate::remove_ready_marker(config.ready_file); !removed) {
    return fail(removed.error().message);
  }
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
                                          .max_llm_calls_per_org = config.max_llm_calls_per_org},
      .on_ready = [&config] {
        return cms::generate::write_ready_marker(config.ready_file);
      }};
  auto daemon = cms::generate::GeneratorDaemon{**transport, **bank, *state, std::move(limits)};
  auto finished = std::atomic<bool>{false};
  auto watcher = std::thread([&daemon, &finished] {
    while (!finished.load() && g_stop == 0) {
      std::this_thread::sleep_for(SHUTDOWN_POLL);
    }
    if (g_stop != 0) {
      daemon.stop();
    }
  });
  const auto report = daemon.run();
  finished.store(true);
  watcher.join();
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
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);
    const auto lookup = cms::generate::environment_lookup();
    const auto model_config = cms::generate::read_model_config(lookup);
    if (!model_config) {
      std::fprintf(stderr, "cms-generate-daemon: %s\n", model_config.error().message.c_str());
      return CONFIG_REFUSED;
    }
    const auto daemon_config = cms::generate::read_daemon_config(lookup);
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
