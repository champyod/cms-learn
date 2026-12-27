#include <cms/judge/archive.hpp>
#include <cms/judge/nats_runtime.hpp>
#include <cms/judge/runtime_config.hpp>
#include <cms/judge/s3_bundle.hpp>
#include <cms/judge/worker.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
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
using cms::judge::runtime::NatsEventPublisher;

constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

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

  [[nodiscard]] auto heartbeat_count() const noexcept -> std::uint64_t { return heartbeats_; }
  [[nodiscard]] auto acknowledged_count() const noexcept -> std::size_t {
    return acknowledged_.size();
  }

 private:
  std::vector<StreamMessage> messages_;
  std::size_t cursor_{0};
  std::size_t next_token_{0};
  std::vector<std::string> acknowledged_;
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

auto run_file_worker(const Arguments& args) -> cms::Result<std::size_t> {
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
    auto summary = worker.poll_once();
    if (!summary.has_value()) {
      return std::unexpected(summary.error());
    }
    if (!summary->has_value()) {
      break;
    }
    ++handled;
  }
  return handled;
}

void run_nats_job_loop(JudgeWorker& worker, JetStreamJobStream& stream) {
  while (true) {
    auto message = stream.next_message();
    if (!message.has_value()) {
      std::fprintf(stderr, "cms_judge_worker: nats pull failed: %s\n",
                   message.error().message.c_str());
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    if (!message->has_value()) {
      continue;
    }
    auto summary = worker.process_message(**message);
    if (!summary.has_value()) {
      std::fprintf(stderr, "cms_judge_worker: job processing failed: %s\n",
                   summary.error().message.c_str());
      if (auto nacked = stream.negative_acknowledge((*message)->ack_token); !nacked.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
      }
      continue;
    }
    std::cout << "cms_judge_worker: job " << summary->job_id << " published "
              << summary->events_published << " event(s)\n"
              << std::flush;
  }
}

auto run_nats_worker() -> cms::Result<void> {
  auto ready_override = cms::judge::runtime::process_environment("CMS_JUDGE_READY_FILE");
  cms::judge::runtime::remove_ready_file(
      ready_override.empty() ? std::string{cms::judge::runtime::DEFAULT_READY_FILE}
                             : ready_override);
  auto config = cms::judge::runtime::load_runtime_config(
      cms::judge::runtime::process_environment);
  if (!config.has_value()) {
    return std::unexpected(config.error());
  }
  auto& mode = config->nats_mode;
  auto executor = NsjailExecutor::create(NsjailExecutorConfig{
      .nsjail_path = mode.nsjail_path,
      .cgroup_root = mode.cgroup_root,
      .config_directory = (std::filesystem::path{mode.scratch_root} / "config").string(),
      .cgroup_cpu_percent = 100,
  });
  if (!executor.has_value()) {
    return std::unexpected(executor.error());
  }
  auto stream = JetStreamJobStream{
      mode.nats, JudgeJobConsumerOptions{.ack_wait_ms = mode.ack_wait_ms}};
  auto publisher = NatsEventPublisher{mode.nats};
  if (auto connected = stream.connect(); !connected.has_value()) {
    return std::unexpected(cms::Error::make(
        connected.error().code, "NATS consumer is not ready: " + connected.error().message));
  }
  if (auto connected = publisher.connect(); !connected.has_value()) {
    return std::unexpected(cms::Error::make(
        connected.error().code, "NATS event publisher is not ready: " + connected.error().message));
  }
  if (auto ready = cms::judge::runtime::write_ready_file(mode.ready_file); !ready.has_value()) {
    return std::unexpected(ready.error());
  }
  std::cout << "cms_judge_worker: ready (mode=nats)\n" << std::flush;
  auto bundles = cms::judge::runtime::S3BundleReader{mode.s3};
  auto worker = JudgeWorker{std::move(config->worker), stream, bundles, *executor, publisher};
  run_nats_job_loop(worker, stream);
  return {};
}

}  // namespace

auto main(int argc, char** argv) -> int {
  if (sodium_init() < 0) {
    std::cerr << "cms_judge_worker: libsodium failed to initialize\n";
    return 1;
  }
  auto args = parse_arguments(argc, argv);
  if (!args.has_value()) {
    std::cerr << "cms_judge_worker: " << args.error().message << '\n';
    return 1;
  }
  if (args->mode == "nats") {
    auto ran = run_nats_worker();
    if (!ran.has_value()) {
      std::cerr << "cms_judge_worker: " << ran.error().message << '\n';
      return 1;
    }
    return 0;
  }
  auto handled = run_file_worker(*args);
  if (!handled.has_value()) {
    std::cerr << "cms_judge_worker: " << handled.error().message << '\n';
    return 1;
  }
  std::cout << "cms_judge_worker: processed " << *handled << " job(s)\n";
  return 0;
}
