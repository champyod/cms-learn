#include <cms/judge/archive.hpp>
#include <cms/judge/handoff.hpp>
#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/runtime_config.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/telemetry.hpp>
#include <cms/judge/worker.hpp>
#include <cms/obs/observability.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <sodium.h>

namespace {

using cms::judge::nsjail::BundleReader;
using cms::judge::nsjail::EventPublisher;
using cms::judge::nsjail::JudgeWorker;
using cms::judge::nsjail::MessageStream;
using cms::judge::nsjail::NsjailExecutor;
using cms::judge::nsjail::NsjailExecutorConfig;
using cms::judge::nsjail::PublishedEvent;
using cms::judge::nsjail::StreamMessage;
using cms::judge::nsjail::WorkerRunSummary;
using cms::judge::runtime::JetStreamJobStream;
using cms::judge::runtime::JudgeJobConsumerOptions;
using cms::judge::runtime::JudgeRole;
using cms::judge::runtime::NatsEventPublisher;
using cms::judge::telemetry::begin_job_span;
using cms::judge::telemetry::finish_job_span;
using cms::judge::telemetry::JUDGE_JOB_BROKER_OPERATION;
using cms::judge::telemetry::JUDGE_JOB_RUNNER_OPERATION;
using cms::judge::telemetry::JUDGE_JOB_SUBMISSION_OPERATION;

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_shutdown_signal(int /*signal_number*/) {
  g_stop_requested = 1;
}

auto stop_requested() -> bool {
  return g_stop_requested != 0;
}

void install_signal_handlers() {
  std::signal(SIGINT, handle_shutdown_signal);
  std::signal(SIGTERM, handle_shutdown_signal);
}

constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

auto message_traceparent(const cms::judge::nsjail::StreamMessage& message) -> std::string {
  auto job = cms::judge::wire::decode_judge_job(message.payload);
  return job.has_value() ? job->traceparent : std::string{};
}

auto bytes_to_hex(std::span<const std::byte> bytes) -> std::string {
  auto out = std::string{};
  out.reserve(bytes.size() * 2U);
  for (const auto byte : bytes) {
    const auto value = std::to_integer<unsigned int>(byte);
    out.push_back(HEX_DIGITS[(value >> 4U) & 0x0FU]);
    out.push_back(HEX_DIGITS[value & 0x0FU]);
  }
  return out;
}

auto hex_to_bytes(std::string_view hex) -> std::optional<std::vector<std::byte>> {
  if (hex.size() % 2U != 0U) {
    return std::nullopt;
  }
  auto out = std::vector<std::byte>{};
  out.reserve(hex.size() / 2U);
  const auto nibble = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
      return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
      return 10 + (ch - 'A');
    }
    return -1;
  };
  for (std::size_t index = 0; index < hex.size(); index += 2U) {
    const auto high = nibble(hex[index]);
    const auto low = nibble(hex[index + 1U]);
    if (high < 0 || low < 0) {
      return std::nullopt;
    }
    out.push_back(static_cast<std::byte>((static_cast<unsigned int>(high) << 4U) |
                                         static_cast<unsigned int>(low)));
  }
  return out;
}

class FileMessageStream : public MessageStream {
 public:
  explicit FileMessageStream(const std::filesystem::path& path) {
    auto input = std::ifstream{path};
    auto line = std::string{};
    while (std::getline(input, line)) {
      const auto first = line.find('\t');
      if (first == std::string::npos) {
        continue;
      }
      const auto second = line.find('\t', first + 1U);
      auto payload = hex_to_bytes(line.substr(first + 1U, second == std::string::npos
                                                               ? std::string::npos
                                                               : second - first - 1U));
      if (!payload.has_value()) {
        continue;
      }
      messages_.push_back(StreamMessage{
          .subject = line.substr(0, first),
          .payload = std::move(*payload),
          .ack_token = second == std::string::npos ? std::to_string(next_token_++)
                                                    : line.substr(second + 1U),
          .delivery_count = 1,
      });
    }
  }

  auto next_message() -> cms::Result<std::optional<StreamMessage>> override {
    if (cursor_ >= messages_.size()) {
      return std::optional<StreamMessage>{};
    }
    return std::optional<StreamMessage>{messages_[cursor_++]};
  }

  auto acknowledge(std::string_view ack_token) -> cms::Result<void> override {
    acknowledged_.push_back(std::string{ack_token});
    return {};
  }

  auto extend_progress(std::string_view ack_token) -> cms::Result<void> override {
    (void)ack_token;
    ++heartbeats_;
    return {};
  }

  auto negative_acknowledge(std::string_view ack_token, std::int64_t delay_ms)
      -> cms::Result<void> override {
    (void)delay_ms;
    negative_acknowledged_.push_back(std::string{ack_token});
    return {};
  }

  [[nodiscard]] auto heartbeat_count() const noexcept -> std::uint64_t { return heartbeats_; }
  [[nodiscard]] auto acknowledged_count() const noexcept -> std::size_t {
    return acknowledged_.size();
  }

 private:
  std::vector<StreamMessage> messages_;
  std::size_t cursor_{0};
  std::size_t next_token_{0};
  std::vector<std::string> acknowledged_;
  std::vector<std::string> negative_acknowledged_;
  std::uint64_t heartbeats_{0};
};

class DirectoryBundleReader : public BundleReader {
 public:
  explicit DirectoryBundleReader(std::filesystem::path directory)
      : directory_(std::move(directory)) {}

  auto read_bundle(const cms::judge::wire::ObjectRef& ref) -> cms::Result<std::string> override {
    for (const auto* part : {&ref.bucket, &ref.key}) {
      if (part->empty() || part->front() == '/' || part->find("..") != std::string::npos) {
        return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument,
                                                "bundle reference path is unsafe"));
      }
    }
    const auto path = directory_ / ref.bucket / ref.key;
    auto stream = std::ifstream{path, std::ios::binary};
    if (!stream) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::not_found,
                                              "bundle not found: " + ref.key));
    }
    auto out = std::string{};
    auto buffer = std::array<char, 8192>{};
    while (stream) {
      stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
      const auto count = stream.gcount();
      if (count > 0) {
        out.append(buffer.data(), static_cast<std::size_t>(count));
      }
      if (out.size() > cms::judge::nsjail::MAX_ARCHIVE_BUNDLE_BYTES) {
        return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument,
                                                "bundle exceeds the maximum bundle size"));
      }
    }
    return out;
  }

 private:
  std::filesystem::path directory_;
};

class FileEventPublisher : public EventPublisher {
 public:
  explicit FileEventPublisher(const std::filesystem::path& path) : output_(path, std::ios::app) {}

  auto publish(const PublishedEvent& event) -> cms::Result<void> override {
    if (!output_) {
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable,
                                              "event output file cannot be opened"));
    }
    output_ << event.subject << '\t' << bytes_to_hex(event.payload) << '\n';
    output_.flush();
    if (!output_) {
      return std::unexpected(
          cms::Error::make(cms::ErrorCode::unavailable, "event output write failed"));
    }
    return {};
  }

 private:
  std::ofstream output_;
};

struct Arguments {
  std::string mode{"file"};
  std::optional<JudgeRole> role_override;
  std::uint32_t concurrency_override{0};
  std::string nsjail_path;
  std::string cgroup_root;
  std::string scratch_root;
  std::string deploy_dir;
  std::string jobs_file;
  std::string bundles_dir;
  std::string events_file;
  std::int64_t ack_wait_ms{0};
};

auto parse_arguments(int argc, char** argv) -> cms::Result<Arguments> {
  auto args = Arguments{};
  auto problems = std::vector<std::string>{};
  const auto value_of = [&](int index) -> std::string_view {
    return index + 1 < argc ? std::string_view{argv[index + 1]} : std::string_view{};
  };
  for (int index = 1; index < argc; ++index) {
    const auto flag = std::string_view{argv[index]};
    if (flag == "--mode") {
      args.mode = std::string{value_of(index++)};
    } else if (flag == "--role") {
      auto parsed = cms::judge::runtime::parse_judge_role(value_of(index++));
      if (!parsed.has_value()) {
        problems.emplace_back("--role must be combined, broker, or runner");
      } else {
        args.role_override = *parsed;
      }
    } else if (flag == "--concurrency") {
      const auto text = value_of(index++);
      auto value = std::int64_t{0};
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
      if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value < 1 ||
          value > static_cast<std::int64_t>(cms::judge::runtime::MAX_CONCURRENCY)) {
        problems.emplace_back("--concurrency must be an integer in [1, " +
                              std::to_string(cms::judge::runtime::MAX_CONCURRENCY) + "]");
      } else {
        args.concurrency_override = static_cast<std::uint32_t>(value);
      }
    } else if (flag == "--nsjail") {
      args.nsjail_path = std::string{value_of(index++)};
    } else if (flag == "--cgroup-root") {
      args.cgroup_root = std::string{value_of(index++)};
    } else if (flag == "--scratch-root") {
      args.scratch_root = std::string{value_of(index++)};
    } else if (flag == "--deploy-dir") {
      args.deploy_dir = std::string{value_of(index++)};
    } else if (flag == "--jobs-file") {
      args.jobs_file = std::string{value_of(index++)};
    } else if (flag == "--bundles-dir") {
      args.bundles_dir = std::string{value_of(index++)};
    } else if (flag == "--events-file") {
      args.events_file = std::string{value_of(index++)};
    } else if (flag == "--ack-wait-ms") {
      const auto text = value_of(index++);
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), args.ack_wait_ms);
      if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
          args.ack_wait_ms < 3) {
        problems.emplace_back("--ack-wait-ms must be an integer >= 3");
      }
    } else {
      problems.emplace_back("unknown flag " + std::string{flag});
    }
  }
  if (args.mode != "file" && args.mode != "nats") {
    problems.emplace_back("--mode must be file or nats");
  }
  if (args.mode == "file") {
    for (const auto& [name, value] : std::array<std::pair<const char*, const std::string*>, 7>{{
             {"--nsjail", &args.nsjail_path},
             {"--cgroup-root", &args.cgroup_root},
             {"--scratch-root", &args.scratch_root},
             {"--deploy-dir", &args.deploy_dir},
             {"--jobs-file", &args.jobs_file},
             {"--bundles-dir", &args.bundles_dir},
             {"--events-file", &args.events_file},
         }}) {
      if (value->empty()) {
        problems.emplace_back(std::string{name} + " is required");
      }
    }
    if (args.ack_wait_ms == 0) {
      problems.emplace_back("--ack-wait-ms is required");
    }
  }
  if (!problems.empty()) {
    auto message = std::string{};
    for (std::size_t index = 0; index < problems.size(); ++index) {
      if (index > 0) {
        message += "; ";
      }
      message += problems[index];
    }
    return std::unexpected(cms::Error::make(cms::ErrorCode::invalid_argument, message));
  }
  return args;
}

auto run_file_worker(const Arguments& args, cms::obs::OtlpHttpExporter* exporter)
    -> cms::Result<std::size_t> {
  auto config = cms::judge::nsjail::load_worker_config(
      args.scratch_root, args.deploy_dir, args.ack_wait_ms * 1'000'000LL);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  auto executor = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = args.nsjail_path,
      .cgroup_root = args.cgroup_root,
      .config_directory = std::filesystem::path{args.scratch_root} / "config",
      .cgroup_cpu_percent = 100,
  });
  if (!executor.has_value()) {
    return std::unexpected(executor.error());
  }
  auto stream = FileMessageStream{args.jobs_file};
  auto bundles = DirectoryBundleReader{args.bundles_dir};
  auto events = FileEventPublisher{args.events_file};
  auto worker = JudgeWorker{std::move(*config), stream, bundles, *executor, events};
  auto handled = std::size_t{0};
  while (true) {
    const auto span = begin_job_span(exporter, "");
    auto summary = worker.poll_once();
    if (!summary.has_value()) {
      finish_job_span(exporter, span, JUDGE_JOB_SUBMISSION_OPERATION, false);
      return std::unexpected(summary.error());
    }
    if (!summary->has_value()) {
      break;
    }
    finish_job_span(exporter, span, JUDGE_JOB_SUBMISSION_OPERATION,
                    !(**summary).system_failed && !(**summary).retried);
    ++handled;
  }
  return handled;
}

void run_combined_slot(std::uint32_t slot, const cms::judge::runtime::RuntimeConfig& config,
                       NsjailExecutor& executor, std::mutex& log_mutex,
                       JetStreamJobStream& stream, NatsEventPublisher& publisher,
                       cms::obs::OtlpHttpExporter* exporter) {
  auto bundles = cms::judge::runtime::S3BundleReader{config.nats_mode.s3};
  auto worker = JudgeWorker{config.worker, stream, bundles, executor, publisher};
  while (!stop_requested()) {
    auto message = stream.next_message();
    if (!message.has_value()) {
      const auto lock = std::lock_guard{log_mutex};
      std::fprintf(stderr, "cms_judge_worker[slot=%u]: nats pull failed: %s\n", slot,
                   message.error().message.c_str());
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    if (!message->has_value()) {
      continue;
    }
    const auto span = begin_job_span(exporter, message_traceparent(**message));
    auto summary = worker.process_message(**message);
    if (!summary.has_value()) {
      finish_job_span(exporter, span, JUDGE_JOB_SUBMISSION_OPERATION, false);
      const auto lock = std::lock_guard{log_mutex};
      std::fprintf(stderr, "cms_judge_worker[slot=%u]: job processing failed: %s\n", slot,
                   summary.error().message.c_str());
      if (auto nacked = stream.negative_acknowledge((*message)->ack_token,
                                                    config.nats_mode.retry_delay_ms);
          !nacked.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
      }
      continue;
    }
    finish_job_span(exporter, span, JUDGE_JOB_SUBMISSION_OPERATION,
                    !summary->system_failed && !summary->retried);
    const auto lock = std::lock_guard{log_mutex};
    std::cout << "cms_judge_worker[slot=" << slot << "]: job " << summary->job_id
              << (summary->retried ? " retried after " : " published ")
              << (summary->retried ? summary->retry_delay_ms : static_cast<std::int64_t>(summary->events_published))
              << (summary->retried ? "ms\n" : " event(s)\n")
              << std::flush;
  }
}

void run_broker_slot(std::uint32_t slot, const cms::judge::runtime::HandoffLayout& layout,
                     const cms::judge::runtime::RuntimeConfig& config, std::mutex& log_mutex,
                     JetStreamJobStream& stream, NatsEventPublisher& publisher,
                     cms::obs::OtlpHttpExporter* exporter) {
  auto bundles = cms::judge::runtime::S3BundleReader{config.nats_mode.s3};
  const auto ack_wait_ns = config.nats_mode.ack_wait_ms * 1'000'000LL;
  while (!stop_requested()) {
    auto message = stream.next_message();
    if (!message.has_value()) {
      const auto lock = std::lock_guard{log_mutex};
      std::fprintf(stderr, "cms_judge_broker[slot=%u]: nats pull failed: %s\n", slot,
                   message.error().message.c_str());
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    if (!message->has_value()) {
      continue;
    }
    const auto span = begin_job_span(exporter, message_traceparent(**message));
    auto summary = cms::judge::runtime::run_broker_job(
        layout, **message, stream, bundles, publisher, ack_wait_ns,
        config.nats_mode.max_deliver, config.nats_mode.retry_delay_ms, 25, stop_requested);
    if (!summary.has_value()) {
      finish_job_span(exporter, span, JUDGE_JOB_BROKER_OPERATION, false);
      const auto lock = std::lock_guard{log_mutex};
      std::fprintf(stderr, "cms_judge_broker[slot=%u]: job failed: %s\n", slot,
                   summary.error().message.c_str());
      if (auto nacked = stream.negative_acknowledge((*message)->ack_token,
                                                    config.nats_mode.retry_delay_ms);
          !nacked.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
      }
      continue;
    }
    finish_job_span(exporter, span, JUDGE_JOB_BROKER_OPERATION,
                    !summary->system_failed && !summary->retried);
    const auto lock = std::lock_guard{log_mutex};
    std::cout << "cms_judge_broker[slot=" << slot << "]: job " << summary->job_id
              << (summary->retried ? " retried" : " completed")
              << " (" << summary->events_published << " event(s))\n"
              << std::flush;
  }
}

void run_runner_slot(std::uint32_t slot, const cms::judge::runtime::HandoffLayout& layout,
                     const cms::judge::runtime::RuntimeConfig& config, NsjailExecutor& executor,
                     std::mutex& log_mutex, cms::obs::OtlpHttpExporter* exporter) {
  while (!stop_requested()) {
    auto claimed = cms::judge::runtime::claim_next_handoff_job(layout);
    if (!claimed.has_value()) {
      const auto lock = std::lock_guard{log_mutex};
      std::fprintf(stderr, "cms_judge_runner[slot=%u]: inbox scan failed: %s\n", slot,
                   claimed.error().message.c_str());
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      continue;
    }
    if (!claimed->has_value()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      continue;
    }
    const auto& job_id = **claimed;
    const auto span = begin_job_span(exporter, "");
    auto summary = cms::judge::runtime::process_claimed_handoff_job(layout, job_id, config.worker,
                                                                    executor);
    finish_job_span(exporter, span, JUDGE_JOB_RUNNER_OPERATION,
                    summary.has_value() && !summary->system_failed && !summary->retried);
    const auto lock = std::lock_guard{log_mutex};
    if (!summary.has_value()) {
      std::fprintf(stderr, "cms_judge_runner[slot=%u]: job %s failed: %s\n", slot,
                   job_id.c_str(), summary.error().message.c_str());
    } else {
      std::cout << "cms_judge_runner[slot=" << slot << "]: job " << job_id
                << " finished (" << summary->events_published << " event(s))\n"
                << std::flush;
    }
  }
}

struct ReadyGuard {
  std::string path;
  ~ReadyGuard() { cms::judge::runtime::remove_ready_file(path); }
};

auto run_nats_worker(const Arguments& args, cms::obs::OtlpHttpExporter* exporter)
    -> cms::Result<void> {
  install_signal_handlers();
  auto ready_override = cms::judge::runtime::process_environment("CMS_JUDGE_READY_FILE");
  const auto initial_ready = ready_override.empty()
                                 ? std::string{cms::judge::runtime::DEFAULT_READY_FILE}
                                 : ready_override;
  cms::judge::runtime::remove_ready_file(initial_ready);
  auto config = cms::judge::runtime::load_runtime_config(
      cms::judge::runtime::process_environment, args.role_override, args.concurrency_override);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  const auto& mode = config->nats_mode;
  auto ready_guard = ReadyGuard{.path = mode.ready_file};
  auto log_mutex = std::mutex{};
  const auto role_name = cms::judge::runtime::judge_role_token(mode.role);
  if (mode.role != JudgeRole::broker) {
    if (auto prepared = cms::judge::nsjail::ensure_scratch_root_access(mode.scratch_root);
        !prepared.has_value()) {
      return std::unexpected(prepared.error());
    }
  }

  if (mode.role == JudgeRole::runner) {
    auto layout = cms::judge::runtime::ensure_handoff_directories(mode.handoff_dir);
    if (!layout.has_value()) {
      return std::unexpected(layout.error());
    }
    auto executor = NsjailExecutor::create(NsjailExecutorConfig{
        .nsjail_path = mode.nsjail_path,
        .cgroup_root = mode.cgroup_root,
        .config_directory = (std::filesystem::path{mode.scratch_root} / "config").string(),
        .cgroup_cpu_percent = 100,
        .outside_uid = mode.outside_uid,
        .outside_gid = mode.outside_gid,
    });
    if (!executor.has_value()) {
      return std::unexpected(executor.error());
    }
    if (auto ready = cms::judge::runtime::write_ready_file(mode.ready_file); !ready.has_value()) {
      return std::unexpected(ready.error());
    }
    std::cout << "cms_judge_worker: ready (mode=nats role=" << role_name
              << " concurrency=" << mode.concurrency << ")\n"
              << std::flush;
    auto threads = std::vector<std::thread>{};
    threads.reserve(mode.concurrency);
    for (std::uint32_t slot = 0; slot < mode.concurrency; ++slot) {
      threads.emplace_back([&, slot]() {
        run_runner_slot(slot, *layout, *config, *executor, log_mutex, exporter);
      });
    }
    for (auto& worker_thread : threads) {
      worker_thread.join();
    }
    return {};
  }

  std::optional<cms::judge::runtime::HandoffLayout> layout;
  if (mode.role == JudgeRole::broker) {
    auto ensured = cms::judge::runtime::ensure_handoff_directories(mode.handoff_dir);
    if (!ensured.has_value()) {
      return std::unexpected(ensured.error());
    }
    layout = std::move(*ensured);
  }

  std::optional<NsjailExecutor> executor;
  if (mode.role == JudgeRole::combined) {
    auto created = NsjailExecutor::create(NsjailExecutorConfig{
        .nsjail_path = mode.nsjail_path,
        .cgroup_root = mode.cgroup_root,
        .config_directory = (std::filesystem::path{mode.scratch_root} / "config").string(),
        .cgroup_cpu_percent = 100,
        .outside_uid = mode.outside_uid,
        .outside_gid = mode.outside_gid,
    });
    if (!created.has_value()) {
      return std::unexpected(created.error());
    }
    executor = std::move(*created);
  }

  struct SlotClient {
    std::unique_ptr<JetStreamJobStream> stream;
    std::unique_ptr<NatsEventPublisher> publisher;
  };
  auto clients = std::vector<SlotClient>{};
  clients.reserve(mode.concurrency);
  const auto consumer_options = JudgeJobConsumerOptions{
      .ack_wait_ms = mode.ack_wait_ms,
      .max_deliver = mode.max_deliver,
  };
  for (std::uint32_t slot = 0; slot < mode.concurrency; ++slot) {
    auto slot_nats = mode.nats;
    auto stream = std::make_unique<JetStreamJobStream>(slot_nats, consumer_options);
    auto publisher = std::make_unique<NatsEventPublisher>(std::move(slot_nats));
    if (auto connected = stream->connect(); !connected.has_value()) {
      return std::unexpected(cms::Error::make(
          connected.error().code, "NATS consumer is not ready: " + connected.error().message));
    }
    if (auto connected = publisher->connect(); !connected.has_value()) {
      return std::unexpected(cms::Error::make(
          connected.error().code, "NATS event publisher is not ready: " + connected.error().message));
    }
    clients.push_back(SlotClient{.stream = std::move(stream), .publisher = std::move(publisher)});
  }

  if (auto ready = cms::judge::runtime::write_ready_file(mode.ready_file); !ready.has_value()) {
    return std::unexpected(ready.error());
  }
  std::cout << "cms_judge_worker: ready (mode=nats role=" << role_name
            << " concurrency=" << mode.concurrency << ")\n"
            << std::flush;
  auto threads = std::vector<std::thread>{};
  threads.reserve(mode.concurrency);
  for (std::uint32_t slot = 0; slot < mode.concurrency; ++slot) {
    auto& client = clients[slot];
    if (mode.role == JudgeRole::broker) {
      threads.emplace_back([&, slot]() {
        run_broker_slot(slot, *layout, *config, log_mutex, *client.stream, *client.publisher,
                        exporter);
      });
    } else {
      threads.emplace_back([&, slot]() {
        run_combined_slot(slot, *config, *executor, log_mutex, *client.stream, *client.publisher,
                          exporter);
      });
    }
  }
  for (auto& worker_thread : threads) {
    worker_thread.join();
  }
  std::cout << "cms_judge_worker: drained cleanly\n" << std::flush;
  return {};
}

}  // namespace

auto main(int argc, char** argv) -> int {
  if (sodium_init() < 0) {
    std::cerr << "cms_judge_worker: libsodium failed to initialize\n";
    return 1;
  }
  std::signal(SIGPIPE, SIG_IGN);
  auto started_exporter = cms::obs::start_otlp_http_exporter_from_env("judge");
  if (!started_exporter.has_value()) {
    std::cerr << "cms_judge_worker: " << started_exporter.error().message << '\n';
    return 1;
  }
  const auto& exporter = *started_exporter;
  struct ExporterGuard {
    std::shared_ptr<cms::obs::OtlpHttpExporter> exporter;
    ~ExporterGuard() {
      cms::obs::stop_otlp_http_exporter(exporter);
    }
  };
  auto exporter_guard = ExporterGuard{.exporter = exporter};
  auto args = parse_arguments(argc, argv);
  if (!args.has_value()) {
    std::cerr << "cms_judge_worker: " << args.error().message << '\n';
    return 1;
  }
  if (args->mode == "nats") {
    auto ran = run_nats_worker(*args, exporter.get());
    if (!ran.has_value()) {
      std::cerr << "cms_judge_worker: " << ran.error().message << '\n';
      return 1;
    }
    cms::obs::stop_otlp_http_exporter(exporter);
    return 0;
  }
  auto handled = run_file_worker(*args, exporter.get());
  if (!handled.has_value()) {
    std::cerr << "cms_judge_worker: " << handled.error().message << '\n';
    return 1;
  }
  cms::obs::stop_otlp_http_exporter(exporter);
  std::cout << "cms_judge_worker: processed " << *handled << " job(s)\n";
  return 0;
}
