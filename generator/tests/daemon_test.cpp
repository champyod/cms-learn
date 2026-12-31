#include <cms/generate/daemon.hpp>
#include <cms/generate/claim.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/domain_events.hpp>
#include <cms/generate/job_request.hpp>
#include <cms/generate/judge_client.hpp>
#include <cms/generate/quota.hpp>
#include <cms/generate/service.hpp>
#include <cms/generate/wire.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <cms/bus/nats_bus.hpp>
#include <cms/obs/observability.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/generate/bank.hpp>
#include <cms/testing/scratch_directory.hpp>

#include "live_database.hpp"

namespace {

constexpr std::string_view TEST_TRACEPARENT =
    "00-0123456789abcdef0123456789abcdef-0123456789abcdef-01";
constexpr auto WAIT_LIMIT = std::chrono::milliseconds{4000};

auto read_text(const std::filesystem::path& path) -> std::string {
  auto stream = std::ifstream{path};
  return std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
}

auto line_count(const std::filesystem::path& path) -> std::size_t {
  const auto text = read_text(path);
  return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
}

auto now_ms() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto wait_for_lines(const std::filesystem::path& path, std::size_t count,
                    std::chrono::milliseconds timeout = WAIT_LIMIT) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (line_count(path) >= count) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return line_count(path) >= count;
}

auto wait_for_file(const std::filesystem::path& path,
                   std::chrono::milliseconds timeout = WAIT_LIMIT) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (std::filesystem::exists(path)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return std::filesystem::exists(path);
}

class FakeStream final : public cms::generate::MessageStream {
 public:
  [[nodiscard]] auto next() -> cms::Result<std::optional<cms::generate::WireMessage>> override {
    auto lock = std::unique_lock{mutex_};
    changed_.wait(lock, [this] { return closed_ || fail_next_ || !queue_.empty(); });
    if (fail_next_) {
      fail_next_ = false;
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "the fake stream failed"));
    }
    if (queue_.empty()) {
      return std::optional<cms::generate::WireMessage>{};
    }
    auto message = std::move(queue_.front());
    queue_.pop_front();
    return std::optional<cms::generate::WireMessage>{std::move(message)};
  }

  [[nodiscard]] auto acknowledge(const cms::generate::WireMessage& message)
      -> cms::Result<void> override {
    const auto lock = std::scoped_lock{mutex_};
    acked_.push_back(message);
    changed_.notify_all();
    return {};
  }

  [[nodiscard]] auto nack(const cms::generate::WireMessage& message) -> cms::Result<void> override {
    const auto lock = std::scoped_lock{mutex_};
    nacked_.push_back(message);
    changed_.notify_all();
    return {};
  }

  [[nodiscard]] auto in_progress(const cms::generate::WireMessage&) -> cms::Result<void> override {
    const auto lock = std::scoped_lock{mutex_};
    ++in_progress_;
    changed_.notify_all();
    return {};
  }

  void interrupt() override {
    const auto lock = std::scoped_lock{mutex_};
    closed_ = true;
    changed_.notify_all();
  }

  void fail_next() {
    const auto lock = std::scoped_lock{mutex_};
    fail_next_ = true;
    changed_.notify_all();
  }

  void push(cms::generate::WireMessage message) {
    const auto lock = std::scoped_lock{mutex_};
    queue_.push_back(std::move(message));
    changed_.notify_all();
  }

  [[nodiscard]] auto wait_acked(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return acked_.size() >= count; });
  }

  [[nodiscard]] auto acked_count() const -> std::size_t {
    const auto lock = std::scoped_lock{mutex_};
    return acked_.size();
  }

  [[nodiscard]] auto wait_nacked(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return nacked_.size() >= count; });
  }

  [[nodiscard]] auto nacked_count() const -> std::size_t {
    const auto lock = std::scoped_lock{mutex_};
    return nacked_.size();
  }

  [[nodiscard]] auto wait_in_progress(std::size_t count,
                                      std::chrono::milliseconds timeout = WAIT_LIMIT) -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return in_progress_ >= count; });
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<cms::generate::WireMessage> queue_;
  std::vector<cms::generate::WireMessage> acked_;
  std::vector<cms::generate::WireMessage> nacked_;
  std::size_t in_progress_{0};
  bool closed_{false};
  bool fail_next_{false};
};

class FakeTransport final : public cms::generate::GeneratorTransport {
 public:
  class Borrowed final : public cms::generate::MessageStream {
   public:
    explicit Borrowed(FakeStream& inner) : inner_(inner) {}
    [[nodiscard]] auto next() -> cms::Result<std::optional<cms::generate::WireMessage>> override {
      return inner_.next();
    }
    [[nodiscard]] auto acknowledge(const cms::generate::WireMessage& message)
        -> cms::Result<void> override {
      return inner_.acknowledge(message);
    }
    [[nodiscard]] auto nack(const cms::generate::WireMessage& message) -> cms::Result<void> override {
      return inner_.nack(message);
    }
    [[nodiscard]] auto in_progress(const cms::generate::WireMessage& message)
        -> cms::Result<void> override {
      return inner_.in_progress(message);
    }
    void interrupt() override { inner_.interrupt(); }

   private:
    FakeStream& inner_;
  };

  [[nodiscard]] auto subscribe_jobs()
      -> cms::Result<std::unique_ptr<cms::generate::MessageStream>> override {
    return std::make_unique<Borrowed>(jobs_);
  }

  [[nodiscard]] auto subscribe_cancels()
      -> cms::Result<std::unique_ptr<cms::generate::MessageStream>> override {
    return std::make_unique<Borrowed>(cancels_);
  }

  [[nodiscard]] auto publish(const cms::generate::WireMessage& message)
      -> cms::Result<void> override {
    const auto lock = std::scoped_lock{mutex_};
    published_.push_back(message);
    changed_.notify_all();
    return {};
  }

  [[nodiscard]] auto wait_published(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return published_.size() >= count; });
  }

  [[nodiscard]] auto published() const -> std::vector<cms::generate::WireMessage> {
    const auto lock = std::scoped_lock{mutex_};
    return published_;
  }

  [[nodiscard]] auto jobs() -> FakeStream& { return jobs_; }
  [[nodiscard]] auto cancels() -> FakeStream& { return cancels_; }

 private:
  FakeStream jobs_;
  FakeStream cancels_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<cms::generate::WireMessage> published_;
};

class FakeStateStore final : public cms::generate::JobStateStore {
 public:
  struct FakeJob {
    std::string task_id;
    std::int32_t task_version{1};
    std::string state{"running"};
  };

  void add_job(std::int64_t job_id, std::string_view task_id, std::int32_t version = 1,
               std::string_view state = "running") {
    const auto lock = std::scoped_lock{mutex_};
    jobs_[job_id] = FakeJob{.task_id = std::string{task_id}, .task_version = version,
                            .state = std::string{state}};
  }

  void set_org_calls(std::string_view organization_id, std::size_t calls) {
    const auto lock = std::scoped_lock{mutex_};
    org_calls_[std::string{organization_id}] = calls;
  }

  void set_cancel_failures(std::size_t failures) {
    const auto lock = std::scoped_lock{mutex_};
    cancel_failures_ = failures;
  }

  [[nodiscard]] auto cancel_job(std::int64_t job_id) -> cms::Result<bool> override {
    const auto lock = std::scoped_lock{mutex_};
    if (cancel_failures_ > 0) {
      --cancel_failures_;
      changed_.notify_all();
      return std::unexpected(cms::Error::make(cms::ErrorCode::unavailable, "cancel write failed"));
    }
    const auto found = jobs_.find(job_id);
    if (found == jobs_.end()) {
      return false;
    }
    const auto& state = found->second.state;
    if (state != "queued" && state != "running" && state != "awaiting-evidence") {
      return false;
    }
    found->second.state = "cancelled";
    cancelled_.push_back(job_id);
    changed_.notify_all();
    return true;
  }

  [[nodiscard]] auto fail_job(std::int64_t job_id) -> cms::Result<bool> override {
    const auto lock = std::scoped_lock{mutex_};
    const auto found = jobs_.find(job_id);
    if (found == jobs_.end()) {
      return false;
    }
    const auto& state = found->second.state;
    if (state != "queued" && state != "running" && state != "awaiting-evidence") {
      return false;
    }
    found->second.state = "failed";
    failed_.push_back(job_id);
    changed_.notify_all();
    return true;
  }

  [[nodiscard]] auto release_job(std::int64_t job_id, std::string_view worker)
      -> cms::Result<bool> override {
    (void)worker;
    const auto lock = std::scoped_lock{mutex_};
    const auto found = jobs_.find(job_id);
    if (found == jobs_.end()) {
      return false;
    }
    if (found->second.state != "running") {
      return false;
    }
    found->second.state = "queued";
    released_.push_back(job_id);
    changed_.notify_all();
    return true;
  }

  [[nodiscard]] auto job_task(std::int64_t job_id)
      -> cms::Result<std::optional<cms::generate::JobTaskIdentity>> override {
    const auto lock = std::scoped_lock{mutex_};
    const auto found = jobs_.find(job_id);
    if (found == jobs_.end()) {
      return std::optional<cms::generate::JobTaskIdentity>{};
    }
    return std::optional<cms::generate::JobTaskIdentity>{cms::generate::JobTaskIdentity{
        .task_id = found->second.task_id, .task_version = found->second.task_version}};
  }

  [[nodiscard]] auto job_state(std::int64_t job_id) -> cms::Result<std::optional<std::string>> override {
    const auto lock = std::scoped_lock{mutex_};
    const auto found = jobs_.find(job_id);
    if (found == jobs_.end()) {
      return std::optional<std::string>{};
    }
    return std::optional<std::string>{found->second.state};
  }

  [[nodiscard]] auto org_llm_calls(std::string_view organization_id) -> cms::Result<std::size_t> override {
    const auto lock = std::scoped_lock{mutex_};
    const auto found = org_calls_.find(std::string{organization_id});
    return found == org_calls_.end() ? 0 : found->second;
  }

  void mark_state(std::int64_t job_id, std::string_view state) {
    const auto lock = std::scoped_lock{mutex_};
    if (const auto found = jobs_.find(job_id); found != jobs_.end()) {
      found->second.state = std::string{state};
      changed_.notify_all();
    }
  }

  [[nodiscard]] auto wait_cancelled(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return cancelled_.size() >= count; });
  }

  [[nodiscard]] auto wait_failed(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return failed_.size() >= count; });
  }

  [[nodiscard]] auto wait_released(std::size_t count, std::chrono::milliseconds timeout = WAIT_LIMIT)
      -> bool {
    auto lock = std::unique_lock{mutex_};
    return changed_.wait_for(lock, timeout, [this, count] { return released_.size() >= count; });
  }

  [[nodiscard]] auto cancelled() const -> std::vector<std::int64_t> {
    const auto lock = std::scoped_lock{mutex_};
    return cancelled_;
  }

  [[nodiscard]] auto failed() const -> std::vector<std::int64_t> {
    const auto lock = std::scoped_lock{mutex_};
    return failed_;
  }

  [[nodiscard]] auto released() const -> std::vector<std::int64_t> {
    const auto lock = std::scoped_lock{mutex_};
    return released_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::map<std::int64_t, FakeJob> jobs_;
  std::map<std::string, std::size_t> org_calls_;
  std::size_t cancel_failures_{0};
  std::vector<std::int64_t> cancelled_;
  std::vector<std::int64_t> failed_;
  std::vector<std::int64_t> released_;
};

auto headers_for(std::string_view msg_id) -> std::vector<std::pair<std::string, std::string>> {
  const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = std::string{msg_id},
      .traceparent = std::string{TEST_TRACEPARENT},
      .request_id = "request-1",
      .proto_type = std::string{cms::generate::GENERATOR_JOB_PROTO_TYPE}});
  REQUIRE(headers.has_value());
  return *headers;
}

auto job_message(std::int64_t job_id, std::string_view task_id = "daemon-task",
                 std::int64_t deadline_ms = 0) -> cms::generate::WireMessage {
  if (deadline_ms <= 0) {
    deadline_ms = now_ms() + 60000;
  }
  auto command = cms::generate::GeneratorJobCommand{.idempotency_key = "idem-" + std::to_string(job_id),
                                                    .job_id = job_id,
                                                    .task_id = std::string{task_id},
                                                    .task_version = 1,
                                                    .request_id = "request-1",
                                                    .traceparent = std::string{TEST_TRACEPARENT},
                                                    .deadline_unix_ms = deadline_ms,
                                                    .enqueued_unix_ms = 1};
  return cms::generate::WireMessage{.subject = std::string{cms::generate::GENERATOR_JOB_SUBJECT},
                                    .headers = headers_for("job-" + std::to_string(job_id)),
                                    .payload = cms::generate::encode_generator_job_command(command),
                                    .reply_subject = "reply"};
}

auto cancel_message(std::int64_t job_id) -> cms::generate::WireMessage {
  auto command = cms::generate::GeneratorCancelCommand{.idempotency_key = "cancel-" + std::to_string(job_id),
                                                       .job_id = job_id,
                                                       .cancel_reason = "teacher cancelled",
                                                       .request_id = "request-1",
                                                       .traceparent = std::string{TEST_TRACEPARENT},
                                                       .requested_unix_ms = 1};
  auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = "cancel-" + std::to_string(job_id),
      .traceparent = std::string{TEST_TRACEPARENT},
      .request_id = "request-1",
      .proto_type = std::string{cms::generate::GENERATOR_CANCEL_PROTO_TYPE}});
  REQUIRE(headers.has_value());
  return cms::generate::WireMessage{
      .subject = std::string{cms::generate::GENERATOR_CANCEL_SUBJECT_PREFIX} + std::to_string(job_id),
      .headers = *headers,
      .payload = cms::generate::encode_generator_cancel_command(command),
      .reply_subject = "reply"};
}

auto add_task(cms::generate::MemoryBankClient& bank, std::string_view task_id, std::string_view org) -> void {
  bank.add_task(cms::generate::TaskFacts{.task_id = std::string{task_id},
                                         .task_version = 1,
                                         .topics = {"prefix-sums"},
                                         .organization_id = std::string{org}});
}

auto shell_arguments(std::string_view script) -> std::vector<std::string> {
  return {"/bin/sh", "-c", std::string{script}};
}

class FakeBusPublisher final : public cms::bus::BusPublisher {
 public:
  [[nodiscard]] auto publish(
      std::string_view subject, std::span<const std::pair<std::string, std::string>> headers,
      std::span<const std::uint8_t> payload) -> cms::Result<void> override {
    subject_ = std::string{subject};
    headers_.clear();
    for (const auto& [key, value] : headers) {
      headers_[key] = value;
    }
    payload_.assign(payload.begin(), payload.end());
    return {};
  }

  std::string subject_;
  std::map<std::string, std::string> headers_;
  std::vector<std::uint8_t> payload_;
};

}  // namespace

TEST_CASE("generator command wire payloads round-trip and malformed bytes are refused", "[daemon]") {
  const auto job = cms::generate::GeneratorJobCommand{.idempotency_key = "idem-1",
                                                      .job_id = 77,
                                                      .task_id = "task-9",
                                                      .task_version = 3,
                                                      .request_id = "req-4",
                                                      .traceparent = std::string{TEST_TRACEPARENT},
                                                      .deadline_unix_ms = 1700000000123,
                                                      .enqueued_unix_ms = 1699999999000};
  const auto encoded_job = cms::generate::encode_generator_job_command(job);
  const auto decoded_job = cms::generate::decode_generator_job_command(encoded_job);
  REQUIRE(decoded_job.has_value());
  CHECK(decoded_job->idempotency_key == "idem-1");
  CHECK(decoded_job->job_id == 77);
  CHECK(decoded_job->task_id == "task-9");
  CHECK(decoded_job->task_version == 3);
  CHECK(decoded_job->deadline_unix_ms == 1700000000123);
  CHECK(decoded_job->enqueued_unix_ms == 1699999999000);

  const auto cancel = cms::generate::GeneratorCancelCommand{.idempotency_key = "cancel-2",
                                                            .job_id = 77,
                                                            .cancel_reason = "stop",
                                                            .request_id = "req-4",
                                                            .traceparent = std::string{TEST_TRACEPARENT},
                                                            .requested_unix_ms = 1700000000456};
  const auto decoded_cancel =
      cms::generate::decode_generator_cancel_command(cms::generate::encode_generator_cancel_command(cancel));
  REQUIRE(decoded_cancel.has_value());
  CHECK(decoded_cancel->job_id == 77);
  CHECK(decoded_cancel->cancel_reason == "stop");
  CHECK(decoded_cancel->requested_unix_ms == 1700000000456);

  auto truncated = std::vector<std::uint8_t>{0x0a, 0x20, 'x'};
  CHECK(!cms::generate::decode_generator_job_command(truncated).has_value());
  auto bad_wire = std::vector<std::uint8_t>{0x0b};
  CHECK(!cms::generate::decode_generator_job_command(bad_wire).has_value());
  auto missing_deadline = job;
  missing_deadline.deadline_unix_ms = 0;
  CHECK(!cms::generate::decode_generator_job_command(
             cms::generate::encode_generator_job_command(missing_deadline))
             .has_value());
}

TEST_CASE("a judge probe is published to the NATS probe subject with mandatory wire headers", "[daemon]") {
  auto publisher = FakeBusPublisher{};
  auto client = cms::generate::NatsJudgeClient{publisher};
  const auto request = cms::generate::JudgeProbeRequest{.job_id = "probe-1",
                                                        .run_id = "run-1",
                                                        .task_id = "task-3",
                                                        .task_version = 2,
                                                        .request_id = "req-7",
                                                        .traceparent = std::string{TEST_TRACEPARENT}};

  const auto published = client.submit_generator_probe(request);

  REQUIRE(published.has_value());
  CHECK(publisher.subject_ == "cms.judge.jobs.probe");
  CHECK(publisher.headers_.at("x-cms-proto-type") == "cms.v1.JudgeJob");
  CHECK(publisher.headers_.at("Nats-Msg-Id") == "probe-1");
  CHECK(publisher.headers_.at("x-request-id") == "req-7");
  CHECK(publisher.headers_.at("traceparent") == std::string{TEST_TRACEPARENT});
  REQUIRE(publisher.payload_.size() > 9);
  CHECK(publisher.payload_[0] == 0x0a);
  CHECK(publisher.payload_[1] == 0x07);
  CHECK(std::string(publisher.payload_.begin() + 2, publisher.payload_.begin() + 9) == "probe-1");

  const auto refused = client.submit_generator_probe(cms::generate::JudgeProbeRequest{});
  CHECK(!refused.has_value());
}

TEST_CASE("the quota ledger enforces global, per-org and budget caps", "[daemon]") {
  auto ledger = cms::generate::QuotaLedger{
      cms::generate::QuotaPolicy{.max_concurrent_jobs = 2,
                                 .max_concurrent_jobs_per_org = 1}};
  CHECK(ledger.try_admit("org-a").status == cms::generate::AdmissionStatus::admitted);
  const auto same_org = ledger.try_admit("org-a");
  CHECK(same_org.status == cms::generate::AdmissionStatus::concurrency_limit);
  CHECK(same_org.reason.find("org-a") != std::string::npos);
  CHECK(ledger.try_admit("org-b").status == cms::generate::AdmissionStatus::admitted);
  const auto global = ledger.try_admit("org-c");
  CHECK(global.status == cms::generate::AdmissionStatus::concurrency_limit);
  ledger.release("org-a");
  ledger.release("org-b");
  CHECK(ledger.active_total() == 0);
  auto zero_caps = cms::generate::QuotaLedger{cms::generate::QuotaPolicy{}};
  CHECK(zero_caps.try_admit("org-a").status == cms::generate::AdmissionStatus::concurrency_limit);
}

TEST_CASE("the daemon forks one child per job and acknowledges after it exits", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-run");
  std::filesystem::create_directories(scratch);
  const auto marker = scratch / "marker";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-task", "org-1");
  auto state = FakeStateStore{};
  state.add_job(41, "daemon-task");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("echo $1 > '" + marker.string() + "'"),
      .cancel_grace = std::chrono::milliseconds{500},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 2,
                                          .max_concurrent_jobs_per_org = 2,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(41));

  REQUIRE(transport.jobs().wait_acked(1));
  CHECK(read_text(marker) == "41\n");
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("the daemon records a generator.job span and RED sample on its exporter", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-otlp");
  std::filesystem::create_directories(scratch);
  const auto marker = scratch / "marker";
  auto exporter = cms::obs::OtlpHttpExporter{
      cms::obs::OtlpExporterConfig{.endpoint = "http://127.0.0.1:9", .service_name = "generator"}};
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-otlp-task", "org-otlp");
  auto state = FakeStateStore{};
  state.add_job(43, "daemon-otlp-task");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("echo $1 > '" + marker.string() + "'"),
      .cancel_grace = std::chrono::milliseconds{500},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 2,
                                          .max_concurrent_jobs_per_org = 2,
                                          .max_llm_calls_per_org = 1000},
      .exporter = &exporter};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};
  transport.jobs().push(job_message(43, "daemon-otlp-task"));
  REQUIRE(transport.jobs().wait_acked(1));
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
  const auto spans = exporter.span_queue().drain(10);
  REQUIRE(spans.size() == 1);
  CHECK(spans.front().name == "generator.job");
  CHECK(spans.front().trace_id.size() == cms::obs::TRACE_ID_HEX_LENGTH);
  const auto metrics = exporter.metrics().snapshot();
  REQUIRE(metrics.size() == 1);
  CHECK(metrics.front().operation == "generator.job");
  CHECK(metrics.front().requests == 1);
}

TEST_CASE("a cancel broadcast terminates the child process group and marks the job cancelled", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-cancel");
  std::filesystem::create_directories(scratch);
  const auto started = scratch / "started";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-cancel-task", "org-1");
  auto state = FakeStateStore{};
  state.add_job(42, "daemon-cancel-task");
  const auto script = "trap '' TERM; echo started > '" + started.string() + "'; sleep 30";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{150},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(42, "daemon-cancel-task"));
  REQUIRE(wait_for_file(started));
  transport.cancels().push(cancel_message(42));

  REQUIRE(state.wait_cancelled(1));
  REQUIRE(transport.jobs().wait_acked(1, std::chrono::milliseconds{5000}));
  REQUIRE(transport.cancels().wait_acked(1));
  CHECK(state.cancelled().front() == 42);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a durable-budget-exhausted job is held and nacked without a dead letter", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-budget");
  std::filesystem::create_directories(scratch);
  const auto starts = scratch / "starts";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-budget-task", "org-budget");
  auto state = FakeStateStore{};
  state.add_job(51, "daemon-budget-task");
  state.add_job(52, "daemon-budget-task");
  state.set_org_calls("org-budget", 1);
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("echo $1 >> '" + starts.string() + "'"),
      .cancel_grace = std::chrono::milliseconds{500},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(51, "daemon-budget-task"));
  REQUIRE(transport.jobs().wait_nacked(1));
  CHECK(transport.jobs().acked_count() == 0);
  CHECK(transport.published().empty());
  CHECK(line_count(starts) == 0);
  transport.jobs().push(job_message(52, "daemon-budget-task"));
  REQUIRE(transport.jobs().wait_nacked(2));
  CHECK(transport.published().empty());
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a job past its deadline fails and its child process group is ended", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-deadline");
  std::filesystem::create_directories(scratch);
  const auto started = scratch / "started";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-deadline-task", "org-deadline");
  auto state = FakeStateStore{};
  state.add_job(71, "daemon-deadline-task");
  const auto script = "trap '' TERM; echo started > '" + started.string() + "'; sleep 30";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(71, "daemon-deadline-task", now_ms() + 300));
  REQUIRE(wait_for_file(started));
  REQUIRE(state.wait_failed(1, std::chrono::milliseconds{5000}));
  REQUIRE(transport.jobs().wait_acked(1, std::chrono::milliseconds{5000}));
  CHECK(state.failed().front() == 71);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a per-org concurrency cap holds the next job until the running one finishes", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-concurrency");
  std::filesystem::create_directories(scratch);
  const auto starts = scratch / "started";
  const auto release = scratch / "release";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-cap-task", "org-cap");
  auto state = FakeStateStore{};
  state.add_job(61, "daemon-cap-task");
  state.add_job(62, "daemon-cap-task");
  const auto script = "echo $1 >> '" + starts.string() + "'; while [ ! -f '" + release.string() +
                      "' ]; do sleep 0.05; done";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{500},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 4,
                                          .max_concurrent_jobs_per_org = 1,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(61, "daemon-cap-task"));
  REQUIRE(wait_for_lines(starts, 1));
  transport.jobs().push(job_message(62, "daemon-cap-task"));
  REQUIRE(transport.jobs().wait_nacked(1));
  CHECK(line_count(starts) == 1);
  std::ofstream{release} << "go\n";
  REQUIRE(transport.jobs().wait_acked(1, std::chrono::milliseconds{5000}));
  transport.jobs().push(job_message(62, "daemon-cap-task"));
  REQUIRE(transport.jobs().wait_acked(2, std::chrono::milliseconds{5000}));
  REQUIRE(wait_for_lines(starts, 2));
  const auto text = read_text(starts);
  CHECK(text.find("61\n") != std::string::npos);
  CHECK(text.find("62\n") != std::string::npos);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a crashed child leaves a failed job and the command is acked only after the terminal state", "[daemon]") {
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-crash-task", "org-crash");
  auto state = FakeStateStore{};
  state.add_job(91, "daemon-crash-task", 1, "running");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("exit 3"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(91, "daemon-crash-task"));

  REQUIRE(transport.jobs().wait_acked(1));
  REQUIRE(state.failed().size() == 1);
  CHECK(state.failed().front() == 91);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("the daemon extends the message lease with in-progress heartbeats while a child runs", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-heartbeat");
  std::filesystem::create_directories(scratch);
  const auto release = scratch / "release";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-heartbeat-task", "org-heartbeat");
  auto state = FakeStateStore{};
  state.add_job(92, "daemon-heartbeat-task", 1, "running");
  const auto script = "while [ ! -f '" + release.string() + "' ]; do sleep 0.02; done";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{200},
      .poll_interval = std::chrono::milliseconds{10},
      .heartbeat_interval = std::chrono::milliseconds{40},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(92, "daemon-heartbeat-task"));
  REQUIRE(transport.jobs().wait_in_progress(2, std::chrono::milliseconds{3000}));
  std::ofstream{release} << "go\n";
  REQUIRE(transport.jobs().wait_acked(1));
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a command whose task ref differs from the job row is dead-lettered", "[daemon]") {
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-task", "org-mismatch");
  auto state = FakeStateStore{};
  state.add_job(93, "other-task");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("exit 0"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(93, "daemon-task"));

  REQUIRE(transport.jobs().wait_acked(1));
  REQUIRE(transport.wait_published(1));
  CHECK(transport.published().front().subject == "cms.dlq.generator.jobs");
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a cancel subscription failure is reported and stops the daemon", "[daemon]") {
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  auto state = FakeStateStore{};
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("exit 0"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  transport.cancels().fail_next();
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  const auto result = daemon.run();
  REQUIRE(!result.has_value());
  CHECK(result.error().message.find("cancel subscription failed") != std::string::npos);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
}

TEST_CASE("a cancel is retried until persisted and only then acknowledged", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-cancel-retry");
  std::filesystem::create_directories(scratch);
  const auto started = scratch / "started";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-cancel-retry", "org-retry");
  auto state = FakeStateStore{};
  state.add_job(95, "daemon-cancel-retry");
  state.set_cancel_failures(1);
  const auto script = "trap '' TERM; echo started > '" + started.string() + "'; sleep 30";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .cancel_retry_delay = std::chrono::milliseconds{10},
      .cancel_persist_attempts = 3,
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(95, "daemon-cancel-retry"));
  REQUIRE(wait_for_file(started));
  transport.cancels().push(cancel_message(95));
  REQUIRE(transport.cancels().wait_acked(1, std::chrono::milliseconds{3000}));
  REQUIRE(state.wait_cancelled(1, std::chrono::milliseconds{3000}));
  CHECK(state.cancelled().front() == 95);
  REQUIRE(transport.jobs().wait_acked(1, std::chrono::milliseconds{3000}));
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("shutdown releases the lease back to queued and does not acknowledge it", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-shutdown");
  std::filesystem::create_directories(scratch);
  const auto started = scratch / "started";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-shutdown-task", "org-shutdown");
  auto state = FakeStateStore{};
  state.add_job(96, "daemon-shutdown-task");
  const auto script = "trap '' TERM; echo started > '" + started.string() + "'; sleep 30";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(96, "daemon-shutdown-task"));
  REQUIRE(wait_for_file(started));
  daemon.stop();
  running.join();
  REQUIRE(state.wait_released(1));
  CHECK(state.released().front() == 96);
  CHECK(state.failed().empty());
  const auto settled = state.job_state(96);
  REQUIRE(settled.has_value());
  REQUIRE(settled->has_value());
  CHECK(**settled == "queued");
  CHECK(transport.jobs().acked_count() == 0);
  CHECK(transport.jobs().nacked_count() >= 1);
}

TEST_CASE("a shutdown returns the leased job to queued so another worker can claim it",
          "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = cms::generate::test::live_database();
  const auto scratch = cms::testing::scratch_directory("generator-daemon-shutdown-live");
  std::filesystem::create_directories(scratch);
  const auto started = scratch / "started";
  const auto suffix = std::to_string(::getpid());
  const auto task_id = "daemon-shutdown-live-task-" + suffix;
  const auto worker = std::string{"daemon-shutdown-live-worker"};
  const auto job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = task_id,
                                                    .task_version = 1,
                                                    .brief = "",
                                                    .description = ""});
  REQUIRE(job.has_value());
  database.execute_text(
      "UPDATE generation_jobs SET state = 'running', claimed_by = $2, claimed_at = now(), "
      "lease_expires_at = now() + interval '1 minute' WHERE id = $1",
      {*job, worker});
  auto store = cms::generate::SqlJobStateStore::open(*cms::generate::test::captured_live_dsn(), 4);
  REQUIRE(store.has_value());
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, task_id, "org-shutdown-live");
  const auto script = "trap '' TERM; echo started > '" + started.string() + "'; sleep 30";
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments(script),
      .worker_name = worker,
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, *store, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};
  transport.jobs().push(job_message(*job, task_id));
  REQUIRE(wait_for_file(started));
  daemon.stop();
  running.join();

  auto queued = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
  while (std::chrono::steady_clock::now() < deadline) {
    const auto state = store->job_state(*job);
    if (state && state->has_value() && **state == "queued") {
      queued = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  CHECK(queued);
  auto found_reclaimed = false;
  for (auto attempt = 0; attempt < 64 && !found_reclaimed; ++attempt) {
    const auto reclaimed = cms::generate::claim_job(
        database, "shutdown-reclaimer-" + std::to_string(attempt), std::chrono::seconds{60});
    REQUIRE(reclaimed.has_value());
    REQUIRE(reclaimed->has_value());
    found_reclaimed = (*reclaimed)->id == *job;
  }
  CHECK(found_reclaimed);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
}

TEST_CASE("the daemon holds jobs when the LLM budget cap is zero instead of treating it as unlimited",
          "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-zero-budget");
  std::filesystem::create_directories(scratch);
  const auto starts = scratch / "starts";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-zero-budget", "org-zero");
  auto state = FakeStateStore{};
  state.add_job(97, "daemon-zero-budget");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("echo $1 >> '" + starts.string() + "'"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(97, "daemon-zero-budget"));
  REQUIRE(transport.jobs().wait_nacked(1));
  CHECK(transport.jobs().acked_count() == 0);
  CHECK(line_count(starts) == 0);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a job already persisted cancelled is acknowledged without spawning a child", "[daemon]") {
  const auto scratch = cms::testing::scratch_directory("generator-daemon-persisted-cancel");
  std::filesystem::create_directories(scratch);
  const auto starts = scratch / "starts";
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-persisted-cancel", "org-persisted");
  auto state = FakeStateStore{};
  state.add_job(98, "daemon-persisted-cancel", 1, "cancelled");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("echo $1 >> '" + starts.string() + "'"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};

  transport.jobs().push(job_message(98, "daemon-persisted-cancel"));
  REQUIRE(transport.jobs().wait_acked(1));
  CHECK(line_count(starts) == 0);
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a cancel whose payload job id differs from its subject is dead-lettered", "[daemon]") {
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  auto state = FakeStateStore{};
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("exit 0"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};
  auto message = cancel_message(99);
  message.subject = "cms.generator.cancel.100";
  transport.cancels().push(message);

  REQUIRE(transport.cancels().wait_acked(1));
  REQUIRE(transport.wait_published(1));
  CHECK(transport.published().front().subject == "cms.dlq.generator.cancel");
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("a command deadline beyond the horizon is dead-lettered", "[daemon]") {
  auto transport = FakeTransport{};
  auto bank = cms::generate::MemoryBankClient{};
  add_task(bank, "daemon-horizon-task", "org-horizon");
  auto state = FakeStateStore{};
  state.add_job(101, "daemon-horizon-task");
  auto limits = cms::generate::DaemonLimits{
      .worker_arguments = shell_arguments("exit 0"),
      .cancel_grace = std::chrono::milliseconds{100},
      .poll_interval = std::chrono::milliseconds{10},
      .quota = cms::generate::QuotaPolicy{.max_concurrent_jobs = 64,
                                          .max_concurrent_jobs_per_org = 64,
                                          .max_llm_calls_per_org = 1000}};
  auto daemon = cms::generate::GeneratorDaemon{transport, bank, state, std::move(limits)};
  auto running = std::thread{[&daemon] {
    const auto result = daemon.run();
    CHECK(result.has_value());
  }};
  const auto far = now_ms() + 8LL * 24LL * 60LL * 60LL * 1000LL;
  transport.jobs().push(job_message(101, "daemon-horizon-task", far));

  REQUIRE(transport.jobs().wait_acked(1));
  REQUIRE(transport.wait_published(1));
  CHECK(transport.published().front().subject == "cms.dlq.generator.jobs");
  transport.jobs().interrupt();
  transport.cancels().interrupt();
  running.join();
}

TEST_CASE("the generator database pool size is read from the environment inside its bounds",
          "[daemon]") {
  const auto parse = [](std::string value) {
    return cms::generate::read_db_max_connections(
        [value = std::move(value)](std::string_view name) {
          return name == cms::generate::DB_MAX_CONNECTIONS_VARIABLE ? value : std::string{};
        });
  };
  const auto unset =
      cms::generate::read_db_max_connections([](std::string_view) { return std::string{}; });
  REQUIRE(unset.has_value());
  CHECK(*unset == cms::generate::DEFAULT_DB_MAX_CONNECTIONS);
  CHECK(*unset == 8);

  const auto smallest = parse("1");
  REQUIRE(smallest.has_value());
  CHECK(*smallest == 1);
  const auto normal = parse("8");
  REQUIRE(normal.has_value());
  CHECK(*normal == 8);
  const auto largest = parse("64");
  REQUIRE(largest.has_value());
  CHECK(*largest == 64);

  for (const auto refused : {"0", "65", "-1", "8x", " 8", "8 ", "eight", "999999999999999999999999"}) {
    const auto parsed = parse(refused);
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().code == cms::ErrorCode::invalid_argument);
    CHECK(parsed.error().message.find("CMS_GENERATOR_DB_MAX_CONNECTIONS") != std::string::npos);
  }
}

TEST_CASE("the job state store refuses a pool size outside its bound", "[daemon]") {
  const auto no_dsn = cms::generate::SqlJobStateStore::open("", 8);
  REQUIRE_FALSE(no_dsn.has_value());
  CHECK(no_dsn.error().code == cms::ErrorCode::invalid_argument);
  const auto zero = cms::generate::SqlJobStateStore::open("host=127.0.0.1 port=1 dbname=absent", 0);
  REQUIRE_FALSE(zero.has_value());
  CHECK(zero.error().code == cms::ErrorCode::invalid_argument);
  const auto too_many =
      cms::generate::SqlJobStateStore::open("host=127.0.0.1 port=1 dbname=absent", 65);
  REQUIRE_FALSE(too_many.has_value());
  CHECK(too_many.error().code == cms::ErrorCode::invalid_argument);
}

TEST_CASE("the job state store reuses one pooled connection across its operations",
          "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = cms::generate::test::live_database();
  const auto task_id = "daemon-pool-reuse-" + std::to_string(::getpid());
  const auto job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = task_id,
                                                    .task_version = 1,
                                                    .brief = "brief",
                                                    .description = "description"});
  REQUIRE(job.has_value());

  auto opened = cms::generate::SqlJobStateStore::open(*cms::generate::test::captured_live_dsn(), 4);
  REQUIRE(opened.has_value());
  auto& store = *opened;
  CHECK(store.pool().config().min_connections == 1);
  CHECK(store.pool().config().max_connections == 4);
  CHECK(store.pool().total_count() == 1);

  for (auto round = 0; round < 10; ++round) {
    const auto state = store.job_state(*job);
    REQUIRE(state.has_value());
    REQUIRE(state->has_value());
    CHECK(**state == "queued");

    const auto identity = store.job_task(*job);
    REQUIRE(identity.has_value());
    REQUIRE(identity->has_value());
    CHECK((*identity)->task_id == task_id);
    CHECK((*identity)->task_version == 1);

    const auto calls = store.org_llm_calls("org-" + task_id);
    REQUIRE(calls.has_value());
    CHECK(*calls == 0);
  }
  CHECK(store.pool().total_count() == 1);
  CHECK(store.pool().idle_count() == 1);
  CHECK(store.pool().active_count() == 0);
}

TEST_CASE("the job state store persists cancellations and failures through its pool",
          "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = cms::generate::test::live_database();
  const auto prefix = "daemon-pool-end-" + std::to_string(::getpid());
  const auto cancelled_job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = prefix + "-cancel",
                                                    .task_version = 1,
                                                    .brief = "brief",
                                                    .description = "description"});
  REQUIRE(cancelled_job.has_value());
  const auto failed_job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = prefix + "-fail",
                                                    .task_version = 1,
                                                    .brief = "brief",
                                                    .description = "description"});
  REQUIRE(failed_job.has_value());

  auto opened = cms::generate::SqlJobStateStore::open(*cms::generate::test::captured_live_dsn(), 2);
  REQUIRE(opened.has_value());
  auto& store = *opened;

  const auto cancelled = store.cancel_job(*cancelled_job);
  REQUIRE(cancelled.has_value());
  CHECK(*cancelled);
  const auto cancelled_state = store.job_state(*cancelled_job);
  REQUIRE(cancelled_state.has_value());
  CHECK(cancelled_state->value_or(std::string{}) == "cancelled");
  const auto again = store.cancel_job(*cancelled_job);
  REQUIRE(again.has_value());
  CHECK_FALSE(*again);
  const auto fail_terminal = store.fail_job(*cancelled_job);
  REQUIRE(fail_terminal.has_value());
  CHECK_FALSE(*fail_terminal);

  const auto failed = store.fail_job(*failed_job);
  REQUIRE(failed.has_value());
  CHECK(*failed);
  const auto failed_state = store.job_state(*failed_job);
  REQUIRE(failed_state.has_value());
  CHECK(failed_state->value_or(std::string{}) == "failed");

  const auto missing_state = store.job_state(0);
  REQUIRE(missing_state.has_value());
  CHECK_FALSE(missing_state->has_value());
  const auto missing_task = store.job_task(0);
  REQUIRE(missing_task.has_value());
  CHECK_FALSE(missing_task->has_value());

  const auto invalid_cancel = store.cancel_job(0);
  REQUIRE_FALSE(invalid_cancel.has_value());
  CHECK(invalid_cancel.error().code == cms::ErrorCode::invalid_argument);
  CHECK(invalid_cancel.error().message == "a cancellation names a positive generation job id");
  const auto invalid_fail = store.fail_job(0);
  REQUIRE_FALSE(invalid_fail.has_value());
  CHECK(invalid_fail.error().message == "a failure names a positive generation job id");

  CHECK(store.pool().total_count() == 1);
}

TEST_CASE("the job state store never exceeds its configured connection bound", "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  const auto dsn = std::string{*cms::generate::test::captured_live_dsn()};
  auto opened = cms::generate::SqlJobStateStore::open(dsn, 2);
  REQUIRE(opened.has_value());
  auto& store = *opened;

  auto admin = cms::db::PgPool::create(cms::db::PoolConfig{
      .dsn = dsn,
      .min_connections = 1,
      .max_connections = 1,
      .acquire_timeout_ms = 5'000,
      .statement_timeout_ms = 5'000,
      .application_name = std::string{"cms-generator-pool-lock"}});
  REQUIRE(admin.has_value());
  auto blocker = (*admin)->acquire();
  REQUIRE(blocker.has_value());
  auto transaction = cms::db::PgTransaction::begin(*blocker);
  REQUIRE(transaction.has_value());
  const auto locked =
      transaction->exec_params("LOCK TABLE llm_budget_usage IN ACCESS EXCLUSIVE MODE", {});
  REQUIRE(locked.has_value());

  constexpr auto CALLERS = 4;
  auto succeeded = std::atomic<int>{0};
  auto failed = std::atomic<int>{0};
  auto callers = std::vector<std::thread>{};
  callers.reserve(CALLERS);
  for (auto index = 0; index < CALLERS; ++index) {
    callers.emplace_back([&store, &succeeded, &failed, index] {
      const auto calls = store.org_llm_calls("pool-bound-" + std::to_string(index));
      if (calls.has_value()) {
        succeeded.fetch_add(1);
      } else {
        failed.fetch_add(1);
      }
    });
  }
  const auto wait_for = [](const auto& ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return ready();
  };
  const auto reached_bound = wait_for([&store] { return store.pool().active_count() == 2; });
  CHECK(reached_bound);
  if (reached_bound) {
    CHECK(store.pool().total_count() == 2);
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    CHECK(store.pool().active_count() == 2);
    CHECK(store.pool().total_count() == 2);
  }
  const auto released = transaction->rollback();
  for (auto& caller : callers) {
    caller.join();
  }
  REQUIRE(released.has_value());
  CHECK(succeeded.load() == CALLERS);
  CHECK(failed.load() == 0);
  CHECK(store.pool().active_count() == 0);
  CHECK(store.pool().idle_count() == 2);
  CHECK(store.pool().total_count() == 2);
}

TEST_CASE("GeneratorService enqueues, reads and cancels jobs through the leased store",
          "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto pool = cms::db::PgPool::create(cms::db::PoolConfig{
      .dsn = *cms::generate::test::captured_live_dsn(),
      .min_connections = 1,
      .max_connections = 2,
      .acquire_timeout_ms = 5000,
      .statement_timeout_ms = 5000,
      .application_name = std::string{"generator-service-test"}});
  REQUIRE(pool.has_value());
  auto service = cms::generate::GeneratorService{**pool};
  const auto suffix = std::to_string(::getpid());
  auto enqueue = cms::v1::EnqueueGenerationJobRequest{};
  enqueue.set_idempotency_key("service-enqueue-" + suffix);
  enqueue.mutable_task_ref()->set_task_id("service-task-" + suffix);
  enqueue.mutable_task_ref()->set_task_version(1);
  enqueue.set_brief("brief");
  enqueue.set_description("description");
  auto response = cms::v1::EnqueueGenerationJobResponse{};
  auto context = grpc::ServerContext{};
  const auto created = service.EnqueueGenerationJob(&context, &enqueue, &response);
  REQUIRE(created.ok());
  const auto job_id = response.job_id();
  CHECK(job_id > 0);
  CHECK(response.state() == cms::v1::GENERATION_JOB_STATE_QUEUED);

  auto again = cms::v1::EnqueueGenerationJobResponse{};
  const auto repeated = service.EnqueueGenerationJob(&context, &enqueue, &again);
  REQUIRE(repeated.ok());
  CHECK(again.job_id() == job_id);

  auto get_request = cms::v1::GetGenerationJobRequest{};
  get_request.set_job_id(job_id);
  auto fetched = cms::v1::GetGenerationJobResponse{};
  const auto got = service.GetGenerationJob(&context, &get_request, &fetched);
  REQUIRE(got.ok());
  CHECK(fetched.task_ref().task_id() == "service-task-" + suffix);
  CHECK(fetched.task_ref().task_version() == 1);
  CHECK(fetched.state() == cms::v1::GENERATION_JOB_STATE_QUEUED);
  CHECK(fetched.attempts() == 0);

  auto cancel_request = cms::v1::CancelGenerationJobRequest{};
  cancel_request.set_job_id(job_id);
  auto cancelled = cms::v1::CancelGenerationJobResponse{};
  const auto cancel_status = service.CancelGenerationJob(&context, &cancel_request, &cancelled);
  REQUIRE(cancel_status.ok());
  CHECK(cancelled.cancelled());
  auto fetched_again = cms::v1::GetGenerationJobResponse{};
  REQUIRE(service.GetGenerationJob(&context, &get_request, &fetched_again).ok());
  CHECK(fetched_again.state() == cms::v1::GENERATION_JOB_STATE_CANCELLED);
  auto cancel_again = cms::v1::CancelGenerationJobResponse{};
  REQUIRE(service.CancelGenerationJob(&context, &cancel_request, &cancel_again).ok());
  CHECK_FALSE(cancel_again.cancelled());
}

TEST_CASE("account_closed erasure deletes generator approvals for the principal",
          "[daemon][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = cms::generate::test::live_database();
  const auto suffix = std::to_string(::getpid());
  const auto job = cms::generate::enqueue_job(
      database, cms::generate::GenerationJobRequest{.task_id = "erase-task-" + suffix,
                                                    .task_version = 1,
                                                    .brief = "brief",
                                                    .description = "description"});
  REQUIRE(job.has_value());
  const auto principal = std::string{"11111111-1111-4111-8111-111111111111"};
  database.execute_text(
      "INSERT INTO generation_approvals (id, job_id, task_id, task_version, "
      "approver_principal_id, approved) VALUES (gen_random_uuid(), $1, $2, 1, $3::uuid, true)",
      {*job, "erase-task-" + suffix, principal});
  auto pool = cms::db::PgPool::create(cms::db::PoolConfig{
      .dsn = *cms::generate::test::captured_live_dsn(),
      .min_connections = 1,
      .max_connections = 1,
      .acquire_timeout_ms = 5000,
      .statement_timeout_ms = 5000,
      .application_name = std::string{"generator-erase-test"}});
  REQUIRE(pool.has_value());
  const auto erased = cms::generate::erase_approvals_for_principal(**pool, principal);
  REQUIRE(erased.has_value());
  CHECK(*erased >= 1);
  const auto remaining_rows = database.query_text(
      "SELECT count(*)::text FROM generation_approvals WHERE approver_principal_id = $1::uuid",
      {principal});
  CHECK(remaining_rows.text(0) == "0");
}
