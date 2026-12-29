#include <cms/generate/executor.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <unistd.h>

#include <cms/bus/nats_bus.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/nats_wire.hpp>
#include <cms/object_store.hpp>
#include <cms/v1/judge.pb.h>

#include "nats_client_config.hpp"

namespace cms::generate {
namespace {

constexpr std::string_view PROBE_SUBJECT = "cms.judge.jobs.probe";
constexpr std::string_view JUDGE_JOBS_STREAM = "CMS_JUDGE_JOBS";
constexpr std::string_view JUDGE_EVENTS_STREAM = "CMS_JUDGE_EVENTS";
constexpr std::string_view JUDGE_EVENT_PROTO_TYPE = "cms.v1.JudgeJob";
constexpr std::string_view TRACEPARENT = "00-00000000000000000000000000000001-0000000000000001-01";
constexpr std::chrono::seconds PROBE_DEADLINE{120};

std::mutex& backend_mutex() {
  static auto mutex = std::mutex{};
  return mutex;
}

std::shared_ptr<ProgramBackend>& backend_slot() {
  static auto slot = std::shared_ptr<ProgramBackend>{};
  return slot;
}

auto now_ms() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto first_line(std::string_view text) -> std::string {
  const auto end = text.find('\n');
  return std::string{end == std::string_view::npos ? text : text.substr(0, end)};
}

void append_tar_entry(std::vector<std::uint8_t>& out, std::string_view name, std::string_view data,
                      std::uint32_t mode) {
  auto header = std::array<char, 512>{};
  auto put = [&header](std::size_t offset, std::string_view text) {
    for (std::size_t index = 0; index < text.size() && offset + index < header.size(); ++index) {
      header[offset + index] = text[index];
    }
  };
  put(0, name);
  auto put_field = [&header](std::size_t offset, std::size_t width, std::uint64_t value,
                             char terminator) {
    for (std::size_t index = 0; index < width; ++index) {
      header[offset + index] = '0';
    }
    auto position = width - 1;
    while (value > 0 && position > 0) {
      header[offset + --position] = static_cast<char>('0' + (value & 7U));
      value >>= 3U;
    }
    header[offset + width - 1] = terminator;
  };
  put_field(100, 8, mode, '\0');
  put_field(108, 8, 0, '\0');
  put_field(116, 8, 0, '\0');
  put_field(124, 12, data.size(), '\0');
  put_field(136, 12, 0, '\0');
  put(148, "        ");
  header[156] = '0';
  put(257, "ustar");
  put(263, "00");
  std::uint64_t sum = 0;
  for (const auto ch : header) {
    sum += static_cast<unsigned char>(ch);
  }
  auto checksum = std::array<char, 8>{};
  for (auto index = std::size_t{0}; index < 6; ++index) {
    checksum[5 - index] = static_cast<char>('0' + (sum & 7U));
    sum >>= 3U;
  }
  checksum[6] = '\0';
  checksum[7] = ' ';
  for (auto index = std::size_t{0}; index < 8; ++index) {
    header[148 + index] = checksum[index];
  }
  out.insert(out.end(), header.begin(), header.end());
  for (const auto ch : data) {
    out.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
  }
  while (out.size() % 512 != 0) {
    out.push_back(0);
  }
}

auto task_archive(std::string_view input, std::string_view answer) -> std::string {
  auto bytes = std::vector<std::uint8_t>{};
  append_tar_entry(bytes, "input.txt", input, 0644);
  append_tar_entry(bytes, "answer.txt", answer, 0644);
  append_tar_entry(bytes, "checker", "#!/bin/sh\ncat \"$2\"\n", 0755);
  bytes.resize(bytes.size() + 1024, 0);
  return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

class JudgeBackend final : public ProgramBackend {
 public:
  JudgeBackend(const ModelConfig& config, cms::store::ObjectStore& store)
      : config_(config), store_(store) {}

  auto run_program(std::string_view source, std::string_view input, std::int64_t time_limit_ms)
      -> Result<std::string> override {
    const auto outcome = probe(source, input, "", time_limit_ms);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    if (outcome->verdict != cms::v1::VERDICT_OK) {
      const auto detail = !outcome->message.empty() ? outcome->message : outcome->compiler_output;
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         detail.empty() ? "the judge reported " +
                                                              std::to_string(outcome->verdict)
                                                        : first_line(detail)));
    }
    if (outcome->message.empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "answered the case with nothing"));
    }
    return outcome->message;
  }

  auto run_program_over(std::string_view source, const std::vector<std::string>& inputs,
                        std::int64_t time_limit_ms) -> Result<std::vector<ProgramRun>> override {
    auto runs = std::vector<ProgramRun>{};
    runs.reserve(inputs.size());
    for (const auto& input : inputs) {
      const auto outcome = probe(source, input, "", time_limit_ms);
      if (!outcome) {
        return std::unexpected(outcome.error());
      }
      if (outcome->verdict == cms::v1::VERDICT_COMPILATION_ERROR) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "does not compile: " + first_line(outcome->compiler_output)));
      }
      if (outcome->verdict == cms::v1::VERDICT_OK) {
        runs.push_back(ProgramRun{.is_ok = true, .output = outcome->message});
      } else {
        runs.push_back(ProgramRun{.is_ok = false, .output = {}});
      }
    }
    return runs;
  }

  auto measure_program(std::string_view source, std::string_view input, std::int64_t time_limit_ms)
      -> Result<ProgramMeasurement> override {
    const auto outcome = probe(source, input, "", time_limit_ms);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    if (outcome->verdict != cms::v1::VERDICT_OK) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         outcome->message.empty() ? "the judge reported " +
                                                                        std::to_string(outcome->verdict)
                                                                  : first_line(outcome->message)));
    }
    return ProgramMeasurement{.time_ms = outcome->time_ms,
                              .peak_memory_kb = outcome->memory_kb,
                              .peak_reserved_kb = outcome->memory_kb};
  }

  auto check_oracle(std::string_view source, std::string_view smallest_input,
                    std::int64_t time_limit_ms) -> Result<OracleCheck> override {
    auto answer = run_program(source, smallest_input, time_limit_ms);
    if (!answer) {
      return std::unexpected(answer.error());
    }
    return OracleCheck{.smallest_input = std::string{smallest_input}, .answer = std::move(*answer)};
  }

  auto check_answer(std::string_view checker, std::string_view expected, std::string_view answer,
                    std::int64_t time_limit_ms) -> Result<std::string> override {
    auto wrapped = "#define main checker_main\n" + std::string{checker} +
                   "\n#undef main\nint main(){ char e[]=\"/data/input\"; char a[]=\"/data/answer\"; "
                   "char* argv[]={e,e,a,nullptr}; return checker_main(3, argv); }\n";
    const auto outcome = probe(wrapped, expected, answer, time_limit_ms);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    if (outcome->verdict == cms::v1::VERDICT_OK) {
      return std::string{"ok"};
    }
    if (outcome->verdict == cms::v1::VERDICT_RUNTIME_ERROR) {
      return std::string{"wrong"};
    }
    if (outcome->verdict == cms::v1::VERDICT_COMPILATION_ERROR) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "the checker does not compile"));
    }
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "the checker exited with a judge verdict of " +
                                           std::to_string(outcome->verdict)));
  }

  auto check_proof(std::string_view source) -> Result<void> override {
    const auto outcome = probe("int main(){return 0;}\n", source, "", 1000);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    if (outcome->verdict != cms::v1::VERDICT_OK) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "the prover refused the proof"));
    }
    return {};
  }

 private:
  struct ProbeOutcome {
    cms::v1::Verdict verdict{cms::v1::VERDICT_UNSPECIFIED};
    std::string message;
    std::string compiler_output;
    std::int32_t time_ms{0};
    std::int32_t memory_kb{0};
  };

  auto ensure_client() -> Result<cms::bus::NatsJetStreamClient*> {
    if (client_ == nullptr) {
      auto nats = make_nats_client_config(config_);
      if (!nats) {
        return std::unexpected(nats.error());
      }
      client_ = std::make_unique<cms::bus::NatsJetStreamClient>(*nats);
    }
    return client_.get();
  }

  auto probe(std::string_view source, std::string_view input, std::string_view answer,
             std::int64_t time_limit_ms) -> Result<ProbeOutcome> {
    auto client = ensure_client();
    if (!client) {
      return std::unexpected(client.error());
    }
    const auto job_id = "gen-" + std::to_string(::getpid()) + "-" + std::to_string(++counter_);
    const auto source_key = "generator/exec/" + job_id + "/source.cpp";
    const auto source_digest = store_.write(source_key, source);
    if (!source_digest) {
      return std::unexpected(source_digest.error());
    }
    const auto archive = task_archive(input, answer);
    const auto archive_key = "generator/exec/" + job_id + "/task.tar";
    const auto archive_digest = store_.write(archive_key, archive);
    if (!archive_digest) {
      return std::unexpected(archive_digest.error());
    }
    auto job = cms::v1::JudgeJob{};
    job.set_job_id(job_id);
    job.set_job_kind(cms::v1::JUDGE_JOB_KIND_GENERATOR_PROBE);
    job.set_submission_id(job_id);
    job.set_run_id(job_id);
    job.mutable_task_ref()->set_task_id("generator");
    job.mutable_task_ref()->set_task_version(1);
    job.set_task_kind(cms::v1::TASK_KIND_BATCH);
    job.set_checker_kind(cms::v1::CHECKER_KIND_STANDARD);
    job.set_language(cms::v1::LANGUAGE_ID_CPP17);
    auto* source_ref = job.mutable_source_ref();
    source_ref->set_bucket(config_.store_bucket);
    source_ref->set_key(source_key);
    source_ref->set_sha256_hex(*source_digest);
    source_ref->set_size_bytes(static_cast<std::int64_t>(source.size()));
    auto* archive_ref = job.mutable_task_archive_ref();
    archive_ref->set_bucket(config_.store_bucket);
    archive_ref->set_key(archive_key);
    archive_ref->set_sha256_hex(*archive_digest);
    archive_ref->set_size_bytes(static_cast<std::int64_t>(archive.size()));
    job.set_time_limit_ms(static_cast<std::int32_t>(time_limit_ms > 0 ? time_limit_ms : 1000));
    job.set_memory_used_limit_mb(256);
    job.set_memory_reserved_limit_mb(512);
    job.set_compile_time_limit_ms(10000);
    job.set_compile_memory_limit_mb(512);
    job.set_output_limit_bytes(1024 * 1024);
    job.set_max_binary_bytes(16 * 1024 * 1024);
    job.set_fail_fast_subtask(true);
    job.set_scoring_mode(cms::v1::SCORING_MODE_BEST_PER_SUBTASK);
    job.set_request_id(job_id);
    job.set_traceparent(std::string{TRACEPARENT});
    job.mutable_enqueued_at()->set_seconds(now_ms() / 1000);
    const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
        .msg_id = job_id,
        .traceparent = std::string{TRACEPARENT},
        .request_id = job_id,
        .proto_type = std::string{JUDGE_EVENT_PROTO_TYPE}});
    if (!headers) {
      return std::unexpected(headers.error());
    }
    const auto payload = job.SerializeAsString();
    if (auto published = (*client)->publish(
            PROBE_SUBJECT, *headers,
            std::span<const std::uint8_t>{reinterpret_cast<const std::uint8_t*>(payload.data()),
                                          payload.size()});
        !published) {
      return std::unexpected(published.error());
    }
    const auto consumer = cms::bus::PullConsumerOptions{
        .stream = std::string{JUDGE_EVENTS_STREAM},
        .durable = "generator-exec-" + std::to_string(::getpid()),
        .filter_subject = "cms.judge.events.probe.*",
        .dlq_subject = std::string{},
        .max_deliver = 3,
        .ack_wait_ns = 30'000'000'000LL,
        .batch_size = 1,
        .pull_expires_ms = 250,
    };
    if (!consumer_ready_) {
      if (auto ready = (*client)->ensure_consumer(consumer); !ready) {
        return std::unexpected(ready.error());
      }
      consumer_ready_ = true;
    }
    const auto deadline = std::chrono::steady_clock::now() + PROBE_DEADLINE;
    while (std::chrono::steady_clock::now() < deadline) {
      auto batch = (*client)->pull_batch(consumer);
      if (!batch) {
        return std::unexpected(batch.error());
      }
      for (const auto& message : *batch) {
        auto event = cms::v1::JudgeEvent{};
        const auto parsed = event.ParseFromArray(message.payload.data(),
                                                 static_cast<int>(message.payload.size()));
        (void)(*client)->ack(message.reply_subject);
        if (!parsed || event.job_id() != job_id) {
          continue;
        }
        if (event.event_kind() == cms::v1::JUDGE_EVENT_KIND_RUN_FINISHED ||
            event.event_kind() == cms::v1::JUDGE_EVENT_KIND_SYSTEM_FAILED) {
          return ProbeOutcome{.verdict = event.verdict(),
                              .message = event.message(),
                              .compiler_output = event.compiler_output(),
                              .time_ms = event.time_ms(),
                              .memory_kb = event.memory_kb()};
        }
      }
    }
    return std::unexpected(Error::make(ErrorCode::unavailable, "the judge probe timed out"));
  }

  const ModelConfig& config_;
  cms::store::ObjectStore& store_;
  std::unique_ptr<cms::bus::NatsJetStreamClient> client_;
  bool consumer_ready_{false};
  std::uint64_t counter_{0};
};

}  // namespace

void install_program_backend(std::shared_ptr<ProgramBackend> backend) {
  const auto lock = std::scoped_lock{backend_mutex()};
  backend_slot() = std::move(backend);
}

auto active_program_backend() -> std::shared_ptr<ProgramBackend> {
  const auto lock = std::scoped_lock{backend_mutex()};
  return backend_slot();
}

auto make_judge_program_backend(const ModelConfig& config, cms::store::ObjectStore& store)
    -> std::shared_ptr<ProgramBackend> {
  return std::make_shared<JudgeBackend>(config, store);
}

}  // namespace cms::generate
