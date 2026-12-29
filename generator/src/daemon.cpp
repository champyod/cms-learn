#include <cms/generate/daemon.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <cms/bus/nats_bus.hpp>
#include <cms/generate/claim.hpp>
#include <cms/generate/config.hpp>
#include <cms/obs/observability.hpp>

#include "proto_wire.hpp"

namespace cms::generate {
namespace {

constexpr std::string_view FALLBACK_TRACEPARENT =
    "00-00000000000000000000000000000001-0000000000000001-01";
constexpr std::string_view FALLBACK_REQUEST_ID = "generator-daemon";
constexpr std::int64_t MAX_JOB_DEADLINE_HORIZON_MS = 7LL * 24LL * 60LL * 60LL * 1000LL;
constexpr std::size_t POOL_MIN_CONNECTIONS = 1;
constexpr std::int64_t POOL_ACQUIRE_TIMEOUT_MS = 10'000;
constexpr std::int64_t POOL_STATEMENT_TIMEOUT_MS = 10'000;
constexpr std::string_view POOL_APPLICATION_NAME = "cms-generator";

constexpr std::string_view JOB_TASK_SQL =
    "SELECT task_id, task_version FROM generation_jobs WHERE id = $1";
constexpr std::string_view JOB_STATE_SQL =
    "SELECT state::text FROM generation_jobs WHERE id = $1";
constexpr std::string_view ORG_LLM_CALLS_SQL =
    "SELECT COALESCE((SELECT reserved_calls FROM llm_budget_usage "
    "WHERE organization_id = $1 "
    "AND budget_period = to_char(now() at time zone 'UTC', 'YYYY-MM')), 0)::bigint";

auto header_value(const WireMessage& message, std::string_view name) -> std::string {
  for (const auto& [key, value] : message.headers) {
    if (key == name) {
      return value;
    }
  }
  return {};
}

auto now_ms() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

auto encode_dead_letter(std::string_view original_stream, const WireMessage& original,
                        std::string_view proto_type, std::string_view reason)
    -> std::vector<std::uint8_t> {
  auto out = std::vector<std::uint8_t>{};
  wire_detail::append_string(out, 1, original_stream);
  wire_detail::append_string(out, 2, original.subject);
  wire_detail::append_string(out, 3, proto_type);
  wire_detail::append_string(out, 4, header_value(original, cms::bus::HEADER_MSG_ID));
  if (!original.payload.empty()) {
    wire_detail::append_bytes(out, 5, original.payload);
  }
  wire_detail::append_string(out, 6, reason);
  wire_detail::append_string(out, 8, header_value(original, cms::bus::HEADER_REQUEST_ID));
  wire_detail::append_string(out, 9, header_value(original, cms::bus::HEADER_TRACEPARENT));
  wire_detail::append_timestamp(out, 10, now_ms());
  return out;
}

auto terminal_state(std::string_view state) -> bool {
  return state == "done" || state == "failed" || state == "cancelled";
}

auto unavailable(const Error& failure) -> Error {
  return Error::make(ErrorCode::unavailable, failure.message);
}

auto leased(cms::db::PgPool& pool) -> Result<cms::db::PgConnection> {
  auto connection = pool.acquire();
  if (!connection) {
    return std::unexpected(unavailable(connection.error()));
  }
  return std::move(*connection);
}

}  // namespace

SqlJobStateStore::SqlJobStateStore(std::shared_ptr<cms::db::PgPool> pool)
    : pool_(std::move(pool)) {}

auto SqlJobStateStore::open(std::string_view dsn, std::size_t max_connections)
    -> Result<SqlJobStateStore> {
  if (dsn.empty() || max_connections < MIN_DB_MAX_CONNECTIONS ||
      max_connections > MAX_DB_MAX_CONNECTIONS) {
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        "the generator database pool needs a connection string and a size from " +
            std::to_string(MIN_DB_MAX_CONNECTIONS) + " to " +
            std::to_string(MAX_DB_MAX_CONNECTIONS)));
  }
  auto pool = cms::db::PgPool::create(cms::db::PoolConfig{
      .dsn = std::string{dsn},
      .min_connections = POOL_MIN_CONNECTIONS,
      .max_connections = max_connections,
      .acquire_timeout_ms = POOL_ACQUIRE_TIMEOUT_MS,
      .statement_timeout_ms = POOL_STATEMENT_TIMEOUT_MS,
      .application_name = std::string{POOL_APPLICATION_NAME}});
  if (!pool) {
    return std::unexpected(pool.error());
  }
  return SqlJobStateStore{std::move(*pool)};
}

auto SqlJobStateStore::pool() const noexcept -> const cms::db::PgPool& {
  return *pool_;
}

auto SqlJobStateStore::cancel_job(std::int64_t job_id) -> Result<bool> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  return cms::generate::cancel_job(*connection, job_id);
}

auto SqlJobStateStore::fail_job(std::int64_t job_id) -> Result<bool> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  return cms::generate::fail_job(*connection, job_id);
}

auto SqlJobStateStore::release_job(std::int64_t job_id, std::string_view worker) -> Result<bool> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  return cms::generate::release_claim(*connection, job_id, worker);
}

auto SqlJobStateStore::job_task(std::int64_t job_id) -> Result<std::optional<JobTaskIdentity>> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::int64(job_id)};
  const auto rows = connection->exec_params(JOB_TASK_SQL, params);
  if (!rows) {
    return std::unexpected(unavailable(rows.error()));
  }
  if (rows->row_count() == 0) {
    return std::optional<JobTaskIdentity>{};
  }
  const auto version_text = rows->text(0, 1);
  auto version = std::int32_t{0};
  const auto parsed =
      std::from_chars(version_text.data(), version_text.data() + version_text.size(), version);
  if (parsed.ec != std::errc{} || parsed.ptr != version_text.data() + version_text.size()) {
    return std::unexpected(Error::make(
        ErrorCode::unavailable,
        "generation job " + std::to_string(job_id) + " holds a task version that is not an integer"));
  }
  return std::optional<JobTaskIdentity>{JobTaskIdentity{
      .task_id = std::string{rows->text(0, 0)}, .task_version = version}};
}

auto SqlJobStateStore::job_state(std::int64_t job_id) -> Result<std::optional<std::string>> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::int64(job_id)};
  const auto rows = connection->exec_params(JOB_STATE_SQL, params);
  if (!rows) {
    return std::unexpected(unavailable(rows.error()));
  }
  if (rows->row_count() == 0) {
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{std::string{rows->text(0, 0)}};
}

auto SqlJobStateStore::org_llm_calls(std::string_view organization_id) -> Result<std::size_t> {
  auto connection = leased(*pool_);
  if (!connection) {
    return std::unexpected(connection.error());
  }
  const cms::db::PgParam params[1] = {cms::db::PgParam::text(organization_id)};
  const auto rows = connection->exec_params(ORG_LLM_CALLS_SQL, params);
  if (!rows) {
    return std::unexpected(unavailable(rows.error()));
  }
  if (rows->row_count() == 0) {
    return std::size_t{0};
  }
  const auto count_text = rows->text(0, 0);
  auto count = std::int64_t{0};
  const auto parsed =
      std::from_chars(count_text.data(), count_text.data() + count_text.size(), count);
  if (parsed.ec != std::errc{} || parsed.ptr != count_text.data() + count_text.size()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "the reserved LLM call count came back unreadable"));
  }
  return static_cast<std::size_t>(count < 0 ? 0 : count);
}

GeneratorDaemon::GeneratorDaemon(GeneratorTransport& transport, BankClient& bank,
                                 JobStateStore& state, DaemonLimits limits)
    : transport_(transport), bank_(bank), state_(state), limits_(std::move(limits)),
      quota_(limits_.quota) {}

GeneratorDaemon::~GeneratorDaemon() {
  stop();
  if (cancel_thread_.joinable()) {
    cancel_thread_.join();
  }
  std::unique_lock lock(worker_mutex_);
  workers_done_.wait(lock, [this] { return live_workers_ == 0; });
}

auto GeneratorDaemon::run() -> Result<void> {
  auto jobs = transport_.subscribe_jobs();
  if (!jobs) {
    return std::unexpected(jobs.error());
  }
  auto cancels = transport_.subscribe_cancels();
  if (!cancels) {
    return std::unexpected(cancels.error());
  }
  jobs_stream_ = std::move(*jobs);
  cancels_stream_ = std::move(*cancels);
  cancel_thread_ = std::thread([this] { cancel_loop(); });
  if (limits_.on_ready) {
    auto ready = limits_.on_ready();
    if (!ready) {
      stop();
      if (cancel_thread_.joinable()) {
        cancel_thread_.join();
      }
      return std::unexpected(ready.error());
    }
  }
  while (!stopping_) {
    auto message = jobs_stream_->next();
    if (!message) {
      record_error(message.error().message);
      break;
    }
    if (!message->has_value()) {
      break;
    }
    dispatch_job(std::move(**message));
  }
  stop();
  if (cancel_thread_.joinable()) {
    cancel_thread_.join();
  }
  {
    std::unique_lock lock(worker_mutex_);
    workers_done_.wait(lock, [this] { return live_workers_ == 0; });
  }
  if (failed_.load()) {
    const auto lock = std::scoped_lock{error_mutex_};
    return std::unexpected(Error::make(ErrorCode::unavailable, error_message_));
  }
  return {};
}

void GeneratorDaemon::stop() {
  stopping_ = true;
  if (jobs_stream_ != nullptr) {
    jobs_stream_->interrupt();
  }
  if (cancels_stream_ != nullptr) {
    cancels_stream_->interrupt();
  }
}

void GeneratorDaemon::record_error(std::string_view message) {
  const auto lock = std::scoped_lock{error_mutex_};
  if (error_message_.empty()) {
    error_message_ = std::string{message};
  }
  failed_ = true;
}

void GeneratorDaemon::cancel_loop() {
  while (!stopping_) {
    auto message = cancels_stream_->next();
    if (!message) {
      record_error("the cancel subscription failed: " + message.error().message);
      stop();
      return;
    }
    if (!message->has_value()) {
      return;
    }
    handle_cancel(**message, *cancels_stream_);
  }
}

auto GeneratorDaemon::dead_letter(const WireMessage& original, std::string_view stream_name,
                                  std::string_view dlq_subject, std::string_view proto_type,
                                  std::string_view reason) -> Result<void> {
  auto traceparent = header_value(original, cms::bus::HEADER_TRACEPARENT);
  if (traceparent.empty()) {
    traceparent = std::string{FALLBACK_TRACEPARENT};
  }
  auto request_id = header_value(original, cms::bus::HEADER_REQUEST_ID);
  if (request_id.empty()) {
    request_id = std::string{FALLBACK_REQUEST_ID};
  }
  auto msg_id = header_value(original, cms::bus::HEADER_MSG_ID);
  if (msg_id.empty()) {
    msg_id = "dlq:" + original.subject;
  }
  const auto headers = cms::bus::build_wire_headers(cms::bus::MessageHeaders{
      .msg_id = msg_id,
      .traceparent = traceparent,
      .request_id = request_id,
      .proto_type = std::string{GENERATOR_DLQ_PROTO_TYPE}});
  if (!headers) {
    return std::unexpected(headers.error());
  }
  return transport_.publish(WireMessage{.subject = std::string{dlq_subject},
                                        .headers = *headers,
                                        .payload = encode_dead_letter(stream_name, original, proto_type, reason),
                                        .reply_subject = {}});
}

auto GeneratorDaemon::is_terminal(std::int64_t job_id) -> bool {
  const auto state = state_.job_state(job_id);
  return state && (!state->has_value() || terminal_state(**state));
}

auto GeneratorDaemon::persist_cancel(std::int64_t job_id) -> bool {
  const auto attempts = std::max<std::size_t>(1, limits_.cancel_persist_attempts);
  for (auto attempt = std::size_t{0}; attempt < attempts; ++attempt) {
    const auto cancelled = state_.cancel_job(job_id);
    if (cancelled && *cancelled) {
      return true;
    }
    if (!cancelled && cancelled.error().code != ErrorCode::unavailable) {
      return is_terminal(job_id);
    }
    if (is_terminal(job_id)) {
      return true;
    }
    std::this_thread::sleep_for(limits_.cancel_retry_delay);
  }
  return is_terminal(job_id);
}

auto GeneratorDaemon::settle_after_exit(std::int64_t job_id, std::string_view) -> Result<bool> {
  const auto state = state_.job_state(job_id);
  if (!state) {
    return std::unexpected(state.error());
  }
  if (!state->has_value() || terminal_state(**state)) {
    return true;
  }
  const auto failed = state_.fail_job(job_id);
  if (!failed) {
    return std::unexpected(failed.error());
  }
  return is_terminal(job_id);
}

void GeneratorDaemon::dispatch_job(WireMessage message) {
  const auto discard = [this, &message](std::string_view stream_name, std::string_view dlq_subject,
                                        std::string_view proto_type, std::string_view reason) {
    const auto sent = dead_letter(message, stream_name, dlq_subject, proto_type, reason);
    if (sent) {
      (void)jobs_stream_->acknowledge(message);
    } else {
      (void)jobs_stream_->nack(message);
    }
  };
  const auto decoded = decode_generator_job_command(message.payload);
  if (!decoded) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            decoded.error().message);
    return;
  }
  const auto& command = *decoded;
  if (command.job_id <= 0 || command.task_id.empty() || command.task_version <= 0 ||
      command.deadline_unix_ms <= 0) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            "GeneratorJobCommand needs a positive job id, a task id, a positive task version and a "
            "positive deadline_at");
    return;
  }
  if (command.deadline_unix_ms > now_ms() + MAX_JOB_DEADLINE_HORIZON_MS) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            "GeneratorJobCommand.deadline_at is beyond the 7-day horizon");
    return;
  }
  auto already_cancelled = false;
  {
    const auto lock = std::scoped_lock{active_mutex_};
    already_cancelled = cancelled_jobs_.contains(command.job_id);
  }
  if (already_cancelled) {
    if (persist_cancel(command.job_id)) {
      {
        const auto lock = std::scoped_lock{active_mutex_};
        cancelled_jobs_.erase(command.job_id);
      }
      (void)jobs_stream_->acknowledge(message);
    } else {
      (void)jobs_stream_->nack(message);
    }
    return;
  }
  const auto recorded_task = state_.job_task(command.job_id);
  if (!recorded_task) {
    (void)jobs_stream_->nack(message);
    return;
  }
  if (!recorded_task->has_value()) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            "generation job " + std::to_string(command.job_id) + " is not in the record");
    return;
  }
  const auto persisted_state = state_.job_state(command.job_id);
  if (!persisted_state) {
    (void)jobs_stream_->nack(message);
    return;
  }
  if (persisted_state->has_value() &&
      (terminal_state(**persisted_state) || **persisted_state == "cancelled")) {
    {
      const auto lock = std::scoped_lock{active_mutex_};
      cancelled_jobs_.erase(command.job_id);
    }
    (void)jobs_stream_->acknowledge(message);
    return;
  }
  if ((*recorded_task)->task_id != command.task_id ||
      (*recorded_task)->task_version != command.task_version) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            "GeneratorJobCommand.task_ref does not match the task recorded on job " +
                std::to_string(command.job_id));
    return;
  }
  const auto facts = bank_.task_facts(command.task_id, command.task_version);
  if (!facts) {
    if (facts.error().code == ErrorCode::unavailable) {
      (void)jobs_stream_->nack(message);
      return;
    }
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            facts.error().message);
    return;
  }
  const auto organization = facts->organization_id;
  if (organization.empty()) {
    discard(GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT, GENERATOR_JOB_PROTO_TYPE,
            "the bank boundary supplied no organization for the job");
    return;
  }
  if (limits_.quota.max_llm_calls_per_org == 0) {
    (void)jobs_stream_->nack(message);
    return;
  }
  const auto used = state_.org_llm_calls(organization);
  if (!used) {
    (void)jobs_stream_->nack(message);
    return;
  }
  if (*used >= limits_.quota.max_llm_calls_per_org) {
    (void)jobs_stream_->nack(message);
    return;
  }
  const auto admission = quota_.try_admit(organization);
  if (admission.status != AdmissionStatus::admitted) {
    (void)jobs_stream_->nack(message);
    return;
  }
  if (limits_.worker_arguments.empty()) {
    quota_.release(organization);
    (void)state_.fail_job(command.job_id);
    const auto sent = dead_letter(message, GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT,
                                  GENERATOR_JOB_PROTO_TYPE,
                                  "the daemon was configured with no worker executable");
    if (sent && is_terminal(command.job_id)) {
      (void)jobs_stream_->acknowledge(message);
    } else {
      (void)jobs_stream_->nack(message);
    }
    return;
  }
  auto active = std::make_shared<ActiveJob>();
  active->job_id = command.job_id;
  active->organization_id = organization;
  auto cancelled_meanwhile = false;
  {
    const auto lock = std::scoped_lock{active_mutex_};
    active_[command.job_id] = active;
    cancelled_meanwhile = cancelled_jobs_.contains(command.job_id);
    if (cancelled_meanwhile) {
      active_.erase(command.job_id);
      cancelled_jobs_.erase(command.job_id);
    }
  }
  if (cancelled_meanwhile || active->cancel_requested.load()) {
    {
      const auto lock = std::scoped_lock{active_mutex_};
      active_.erase(command.job_id);
      cancelled_jobs_.erase(command.job_id);
    }
    quota_.release(organization);
    (void)jobs_stream_->acknowledge(message);
    return;
  }
  auto arguments = limits_.worker_arguments;
  arguments.push_back("--job");
  arguments.push_back(std::to_string(command.job_id));
  if (!limits_.worker_name.empty()) {
    arguments.push_back("--worker");
    arguments.push_back(limits_.worker_name);
  }
  auto child = ChildProcess::spawn(arguments);
  if (!child) {
    {
      const auto lock = std::scoped_lock{active_mutex_};
      active_.erase(command.job_id);
    }
    quota_.release(organization);
    (void)state_.fail_job(command.job_id);
    const auto sent = dead_letter(message, GENERATOR_JOB_STREAM, GENERATOR_DLQ_SUBJECT,
                                  GENERATOR_JOB_PROTO_TYPE, child.error().message);
    if (sent && is_terminal(command.job_id)) {
      (void)jobs_stream_->acknowledge(message);
    } else {
      (void)jobs_stream_->nack(message);
    }
    return;
  }
  active->pid.store(child->pid());
  {
    const auto lock = std::scoped_lock{worker_mutex_};
    ++live_workers_;
  }
  const auto deadline = command.deadline_unix_ms;
  std::thread([this, child = std::move(*child), active, message = std::move(message), deadline]() mutable {
    supervise(std::move(child), active, message, deadline);
  }).detach();
}

void GeneratorDaemon::supervise(ChildProcess child, const std::shared_ptr<ActiveJob>& active,
                                const WireMessage& message, std::int64_t deadline_unix_ms) {
  const auto job_started = std::chrono::system_clock::now();
  auto deadline = std::optional<std::chrono::steady_clock::time_point>{};
  if (deadline_unix_ms > 0) {
    const auto remaining = deadline_unix_ms - now_ms();
    deadline = std::chrono::steady_clock::now() +
               std::chrono::milliseconds{std::max<std::int64_t>(remaining, 0)};
  }
  auto term_started = std::optional<std::chrono::steady_clock::time_point>{};
  auto escalation_sent = false;
  auto deadline_failed = false;
  auto shutdown_failed = false;
  auto heartbeat_failed = false;
  auto last_heartbeat = std::chrono::steady_clock::now();
  auto last_cancel_check = std::chrono::steady_clock::now();
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    auto should_terminate = active->cancel_requested.load();
    if (!should_terminate &&
        std::chrono::steady_clock::now() - last_cancel_check >= limits_.cancel_check_interval) {
      last_cancel_check = std::chrono::steady_clock::now();
      const auto state = state_.job_state(active->job_id);
      if (state && state->has_value() && **state == "cancelled") {
        active->cancel_requested.store(true);
        should_terminate = true;
      }
    }
    auto is_deadline = false;
    if (!should_terminate && deadline.has_value() && now >= *deadline) {
      should_terminate = true;
      is_deadline = true;
    }
    if (!should_terminate && stopping_.load()) {
      should_terminate = true;
      shutdown_failed = true;
    }
    if (should_terminate && !term_started.has_value()) {
      (void)child.send_group(SIGTERM);
      term_started = now;
      if (is_deadline && !active->cancel_requested.load() && !deadline_failed) {
        (void)state_.fail_job(active->job_id);
        deadline_failed = true;
      }
    }
    if (term_started.has_value() && !escalation_sent &&
        std::chrono::steady_clock::now() - *term_started >= limits_.cancel_grace) {
      (void)child.send_group(SIGKILL);
      escalation_sent = true;
    }
    if (std::chrono::steady_clock::now() - last_heartbeat >= limits_.heartbeat_interval) {
      if (!jobs_stream_->in_progress(message)) {
        heartbeat_failed = true;
      }
      last_heartbeat = std::chrono::steady_clock::now();
    }
    const auto waited = child.wait_for(limits_.poll_interval);
    if (!waited) {
      (void)child.terminate(limits_.cancel_grace);
      break;
    }
    if (waited->has_value()) {
      break;
    }
  }
  if (active->cancel_requested.load()) {
    (void)persist_cancel(active->job_id);
  }
  auto should_ack = false;
  if (shutdown_failed) {
    (void)state_.release_job(active->job_id, limits_.worker_name);
    should_ack = false;
  } else {
    const auto settled = settle_after_exit(active->job_id, "child exit");
    should_ack = settled && *settled && !heartbeat_failed;
  }
  const auto final_state = state_.job_state(active->job_id);
  record_job_execution(message, active->job_id, job_started, std::chrono::system_clock::now(),
                       final_state && final_state->has_value() && **final_state == "done");
  quota_.release(active->organization_id);
  {
    const auto lock = std::scoped_lock{active_mutex_};
    active_.erase(active->job_id);
    cancelled_jobs_.erase(active->job_id);
  }
  if (jobs_stream_ != nullptr) {
    if (should_ack) {
      (void)jobs_stream_->acknowledge(message);
    } else {
      (void)jobs_stream_->nack(message);
    }
  }
  finish_worker();
}

void GeneratorDaemon::record_job_execution(const WireMessage& message, std::int64_t job_id,
                                           std::chrono::system_clock::time_point started,
                                           std::chrono::system_clock::time_point finished, bool ok) {
  (void)job_id;
  if (limits_.exporter == nullptr) {
    return;
  }
  auto traceparent = header_value(message, cms::bus::HEADER_TRACEPARENT);
  if (traceparent.empty()) {
    traceparent = std::string{FALLBACK_TRACEPARENT};
  }
  auto context = cms::obs::parse_traceparent(traceparent);
  auto generated = cms::obs::TraceContext{};
  if (!context) {
    auto fresh = cms::obs::generate_trace_context(true);
    if (!fresh) {
      return;
    }
    generated = *fresh;
  }
  const auto& trace = context ? *context : generated;
  const auto start_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count();
  const auto end_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(finished.time_since_epoch()).count();
  (void)limits_.exporter->record_span(cms::obs::SpanRecord{
      .name = "generator.job",
      .trace_id = trace.trace_id,
      .span_id = trace.span_id,
      .parent_span_id = {},
      .start_unix_ns = start_ns,
      .end_unix_ns = end_ns,
      .ok = ok,
  });
  const auto duration_ms =
      static_cast<double>(
          std::chrono::duration_cast<std::chrono::microseconds>(finished - started).count()) /
      1000.0;
  limits_.exporter->record_request("generator.job", duration_ms, !ok);
}

void GeneratorDaemon::finish_worker() {
  const auto lock = std::scoped_lock{worker_mutex_};
  if (live_workers_ > 0) {
    --live_workers_;
  }
  workers_done_.notify_all();
}

void GeneratorDaemon::handle_cancel(const WireMessage& message, MessageStream& stream) {
  const auto finish = [this, &message, &stream](std::string_view reason,
                                                bool dead_letter_needed) -> void {
    if (dead_letter_needed) {
      const auto sent = dead_letter(message, GENERATOR_CANCEL_STREAM, GENERATOR_CANCEL_DLQ_SUBJECT,
                                    GENERATOR_CANCEL_PROTO_TYPE, reason);
      if (sent) {
        (void)stream.acknowledge(message);
      } else {
        (void)stream.nack(message);
      }
      return;
    }
    (void)stream.nack(message);
  };
  const auto decoded = decode_generator_cancel_command(message.payload);
  if (!decoded) {
    finish(decoded.error().message, true);
    return;
  }
  const auto& command = *decoded;
  if (command.job_id <= 0) {
    finish("GeneratorCancelCommand needs a positive job id", true);
    return;
  }
  auto subject_matches = message.subject.starts_with(GENERATOR_CANCEL_SUBJECT_PREFIX);
  if (subject_matches) {
    const auto suffix = std::string_view{message.subject}.substr(GENERATOR_CANCEL_SUBJECT_PREFIX.size());
    auto subject_job = std::int64_t{0};
    const auto parsed = std::from_chars(suffix.data(), suffix.data() + suffix.size(), subject_job);
    subject_matches = parsed.ec == std::errc{} && parsed.ptr == suffix.data() + suffix.size() &&
                      subject_job == command.job_id;
  }
  if (!subject_matches) {
    finish("GeneratorCancelCommand.job_id does not match its cancel subject", true);
    return;
  }
  auto pid = pid_t{-1};
  {
    const auto lock = std::scoped_lock{active_mutex_};
    cancelled_jobs_.insert(command.job_id);
    if (const auto found = active_.find(command.job_id); found != active_.end()) {
      found->second->cancel_requested.store(true);
      pid = found->second->pid.load();
    }
  }
  if (pid > 0) {
    (void)::kill(-pid, SIGTERM);
  }
  if (!persist_cancel(command.job_id)) {
    finish("the cancellation could not be persisted", false);
    return;
  }
  (void)stream.acknowledge(message);
}

}  // namespace cms::generate
