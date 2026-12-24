#include "live_common.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <cms/gateway/routes.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/submission.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::size_t MAX_SOURCE_BYTES = 1048576;
constexpr std::string_view SUBMISSION_TOPIC_PREFIX = "cms.judge.events.submission.";
constexpr auto STREAM_RETRY_DELAY = std::chrono::milliseconds(500);

int round_score(double value) {
  if (!std::isfinite(value)) {
    return 0;
  }
  return static_cast<int>(std::llround(value));
}

Result<cms::v1::LanguageId> language_from_token(std::string_view language) {
  if (language == "c17" || language == "c") {
    return cms::v1::LANGUAGE_ID_C17;
  }
  if (language == "cpp11") {
    return cms::v1::LANGUAGE_ID_CPP11;
  }
  if (language == "cpp14") {
    return cms::v1::LANGUAGE_ID_CPP14;
  }
  if (language == "cpp" || language == "c++" || language == "cpp17") {
    return cms::v1::LANGUAGE_ID_CPP17;
  }
  if (language == "cpp20") {
    return cms::v1::LANGUAGE_ID_CPP20;
  }
  if (language == "cpp23") {
    return cms::v1::LANGUAGE_ID_CPP23;
  }
  if (language == "python" || language == "python3" || language == "python3_cpython") {
    return cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON;
  }
  if (language == "python3_pypy") {
    return cms::v1::LANGUAGE_ID_PYTHON3_PYPY;
  }
  if (language == "java" || language == "java_lts") {
    return cms::v1::LANGUAGE_ID_JAVA_LTS;
  }
  if (language == "rust") {
    return cms::v1::LANGUAGE_ID_RUST;
  }
  return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid submission language"));
}

void sleep_while_running(const std::atomic<bool>& stop, std::chrono::milliseconds total) {
  const auto deadline = std::chrono::steady_clock::now() + total;
  while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

class LiveSubmissionClient final : public SubmissionClient {
 public:
  LiveSubmissionClient(SharedChannels channels, BankClient& bank)
      : channels_(std::move(channels)),
        stub_(cms::v1::SubmissionService::NewStub(channels_.submission)),
        bank_(&bank) {}

  Task<Result<SubmissionAccepted>> create_submission(const SessionActor& actor,
                                                     std::string_view task_slug,
                                                     std::string_view language,
                                                     std::string_view source,
                                                     std::string_view idempotency_key) override {
    if (task_slug.empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "task slug is required"));
    }
    auto language_id = language_from_token(language);
    if (!language_id.has_value()) {
      co_return std::unexpected(language_id.error());
    }
    if (source.empty() || source.size() > MAX_SOURCE_BYTES) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "source is empty or exceeds 1 MiB"));
    }
    auto task = co_await bank_->get_task(actor, task_slug, "en");
    if (!task.has_value()) {
      co_return std::unexpected(task.error());
    }
    if (task->task_id.empty()) {
      co_return std::unexpected(Error::make(ErrorCode::not_found, "task not found"));
    }
    cms::v1::CreateSubmissionRequest request;
    request.set_idempotency_key(scoped_idempotency_key(actor, idempotency_key));
    request.mutable_task_ref()->set_task_id(task->task_id);
    request.mutable_task_ref()->set_task_version(task->task_version);
    request.set_language(*language_id);
    request.set_source_bytes(std::string(source));
    cms::v1::CreateSubmissionResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "submission",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = stub_->CreateSubmission(&context, request, &response);
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    SubmissionAccepted accepted;
    accepted.submission_id = response.submission_id();
    accepted.run_id = response.run_id().empty() ? response.job_id() : response.run_id();
    accepted.stream_topic = response.stream_topic().empty()
                                ? std::string(SUBMISSION_TOPIC_PREFIX) + accepted.run_id
                                : response.stream_topic();
    co_return accepted;
  }

  Task<Result<SubmissionStatus>> get_submission(const SessionActor& actor,
                                                std::string_view submission_id) override {
    cms::v1::GetSubmissionRequest request;
    request.set_submission_id(std::string(submission_id));
    request.set_include_source(false);
    cms::v1::GetSubmissionResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "submission",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = stub_->GetSubmission(&context, request, &response);
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    const auto& detail = response.submission();
    const auto& run = detail.active_run();
    SubmissionStatus mapped;
    mapped.submission_id =
        detail.submission_id().empty() ? std::string(submission_id) : detail.submission_id();
    mapped.run_id = run.run_id().empty() ? detail.job_id() : run.run_id();
    mapped.state = submission_state_token(run.status());
    mapped.verdict = verdict_token(run.verdict());
    mapped.score = round_score(run.total_score());
    mapped.max_score = round_score(run.max_score());
    mapped.stream_topic = !detail.stream_topic().empty() ? detail.stream_topic()
                          : !run.stream_topic().empty() ? run.stream_topic()
                                                        : std::string(SUBMISSION_TOPIC_PREFIX) +
                                                              mapped.run_id;
    for (const auto& subtask : run.subtasks()) {
      for (const auto& testcase : subtask.testcases()) {
        mapped.tests.push_back(TestCaseResult{
            testcase.test_ordinal(), verdict_token(testcase.verdict()), testcase.time_ms(),
            testcase.memory_kb(), testcase.checker_message()});
      }
    }
    co_return mapped;
  }

 private:
  SharedChannels channels_;
  std::unique_ptr<cms::v1::SubmissionService::Stub> stub_;
  BankClient* bank_;
};

class GrpcJudgeEventSource final : public JudgeEventSource {
 public:
  explicit GrpcJudgeEventSource(SharedChannels channels)
      : channels_(std::move(channels)),
        stub_(cms::v1::SubmissionService::NewStub(channels_.submission)),
        joiner_([this]() { join_loop(); }) {}

  ~GrpcJudgeEventSource() override {
    std::vector<std::shared_ptr<Subscription>> pending;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto& [id, subscription] : subscriptions_) {
        static_cast<void>(id);
        pending.push_back(subscription);
      }
      subscriptions_.clear();
      accepting_ = false;
    }
    for (const auto& subscription : pending) {
      request_stop(*subscription);
      enqueue_join(subscription);
    }
    {
      std::lock_guard<std::mutex> lock(joiner_mutex_);
      joiner_stopping_ = true;
    }
    joiner_cv_.notify_all();
    if (joiner_.joinable()) {
      joiner_.join();
    }
  }

  std::uint64_t subscribe(const std::string& topic, const std::string& submission_id,
                          const SessionActor& actor, std::int64_t after_event_seq,
                          Callback callback) override {
    auto subscription = std::make_shared<Subscription>();
    subscription->topic = topic;
    subscription->submission_id = submission_id;
    subscription->actor = actor;
    subscription->initial_after_seq = after_event_seq < 0 ? 0 : after_event_seq;
    subscription->callback = std::move(callback);
    const std::uint64_t id = next_id_.fetch_add(1);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!accepting_) {
        return 0;
      }
      subscriptions_.emplace(id, subscription);
    }
    subscription->worker = std::thread([this, subscription]() { run(*subscription); });
    return id;
  }

  void unsubscribe(std::uint64_t subscription_id) override {
    std::shared_ptr<Subscription> subscription;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = subscriptions_.find(subscription_id);
      if (it == subscriptions_.end()) {
        return;
      }
      subscription = it->second;
      subscriptions_.erase(it);
    }
    request_stop(*subscription);
    enqueue_join(std::move(subscription));
  }

 private:
  struct Subscription {
    std::string topic;
    std::string submission_id;
    SessionActor actor;
    Callback callback;
    std::int64_t initial_after_seq{0};
    std::atomic<bool> stop{false};
    std::mutex context_mutex;
    grpc::ClientContext* active_context{nullptr};
    std::thread worker;
  };

  static void request_stop(Subscription& subscription) {
    subscription.stop.store(true);
    std::lock_guard<std::mutex> lock(subscription.context_mutex);
    if (subscription.active_context != nullptr) {
      subscription.active_context->TryCancel();
    }
  }

  void enqueue_join(std::shared_ptr<Subscription> subscription) {
    {
      std::lock_guard<std::mutex> lock(joiner_mutex_);
      if (joiner_stopping_) {
        join_queue_.push_back(std::move(subscription));
        return;
      }
      join_queue_.push_back(std::move(subscription));
    }
    joiner_cv_.notify_one();
  }

  void join_loop() {
    std::unique_lock<std::mutex> lock(joiner_mutex_);
    while (true) {
      joiner_cv_.wait(lock, [this]() { return joiner_stopping_ || !join_queue_.empty(); });
      if (join_queue_.empty()) {
        if (joiner_stopping_) {
          break;
        }
        continue;
      }
      std::vector<std::shared_ptr<Subscription>> batch;
      batch.swap(join_queue_);
      lock.unlock();
      for (const auto& subscription : batch) {
        if (subscription->worker.joinable()) {
          subscription->worker.join();
        }
      }
      lock.lock();
    }
  }

  static JudgeStreamEvent map_event(const std::string& topic, const cms::v1::JudgeEvent& event) {
    JudgeStreamEvent out;
    out.topic = topic;
    out.job_id = event.job_id();
    out.submission_id = event.submission_id();
    out.run_id = event.run_id();
    out.event_seq = event.event_seq();
    out.event_kind = judge_event_kind_token(event.event_kind());
    out.test_ordinal = event.test_ordinal();
    out.verdict = verdict_token(event.verdict());
    out.time_ms = event.time_ms();
    out.memory_kb = event.memory_kb();
    out.message = event.message();
    out.score = event.total_score();
    out.max_score = event.max_score();
    return out;
  }

  static std::string run_id_from_topic(const std::string& topic) {
    if (topic.rfind(SUBMISSION_TOPIC_PREFIX, 0) != 0) {
      return {};
    }
    return topic.substr(SUBMISSION_TOPIC_PREFIX.size());
  }

  bool is_terminal_status(const grpc::Status& status) const {
    const auto code = status.error_code();
    return code == grpc::StatusCode::PERMISSION_DENIED ||
           code == grpc::StatusCode::UNAUTHENTICATED ||
           code == grpc::StatusCode::NOT_FOUND ||
           code == grpc::StatusCode::INVALID_ARGUMENT;
  }

  void run(Subscription& subscription) {
    const std::string run_id = run_id_from_topic(subscription.topic);
    if (run_id.empty() || subscription.submission_id.empty()) {
      return;
    }
    std::int64_t after_seq = subscription.initial_after_seq;
    while (true) {
      {
        std::lock_guard<std::mutex> lock(subscription.context_mutex);
        if (subscription.stop.load()) {
          return;
        }
      }
      cms::v1::StreamJudgeEventsRequest request;
      request.set_submission_id(subscription.submission_id);
      request.set_run_id(run_id);
      request.set_after_event_seq(after_seq);
      CallContext context_holder;
      auto& context = context_holder.context();
      auto options = call_options("submission", subject_for(subscription.actor));
      if (auto stamped = cms::rpc::stamp_outgoing_metadata(context, *channels_.assertions,
                                                           options);
          !stamped) {
        if (stamped.error().code == ErrorCode::permission_denied) {
          return;
        }
        sleep_while_running(subscription.stop, STREAM_RETRY_DELAY);
        continue;
      }
      context.set_deadline(std::chrono::system_clock::now() + std::chrono::hours(1));
      {
        std::lock_guard<std::mutex> lock(subscription.context_mutex);
        if (subscription.stop.load()) {
          return;
        }
        subscription.active_context = &context;
      }
      auto reader = stub_->StreamJudgeEvents(&context, request);
      cms::v1::JudgeEvent event;
      while (!subscription.stop.load() && reader->Read(&event)) {
        if (event.event_seq() > 0) {
          after_seq = event.event_seq();
        }
        if (subscription.callback) {
          subscription.callback(map_event(subscription.topic, event));
        }
      }
      const auto status = reader->Finish();
      {
        std::lock_guard<std::mutex> lock(subscription.context_mutex);
        subscription.active_context = nullptr;
      }
      if (subscription.stop.load() || status.ok() || is_terminal_status(status)) {
        return;
      }
      sleep_while_running(subscription.stop, STREAM_RETRY_DELAY);
    }
  }

  SharedChannels channels_;
  std::unique_ptr<cms::v1::SubmissionService::Stub> stub_;
  std::mutex mutex_;
  std::map<std::uint64_t, std::shared_ptr<Subscription>> subscriptions_;
  bool accepting_{true};
  std::atomic<std::uint64_t> next_id_{1};
  std::mutex joiner_mutex_;
  std::condition_variable joiner_cv_;
  std::vector<std::shared_ptr<Subscription>> join_queue_;
  bool joiner_stopping_{false};
  std::thread joiner_;
};

}  // namespace

std::unique_ptr<SubmissionClient> make_live_submission_client(const SharedChannels& channels,
                                                              BankClient& bank) {
  return std::make_unique<LiveSubmissionClient>(channels, bank);
}

std::shared_ptr<JudgeEventSource> make_live_judge_source(const SharedChannels& channels) {
  return std::make_shared<GrpcJudgeEventSource>(channels);
}

}  // namespace cms::gateway::live_detail
