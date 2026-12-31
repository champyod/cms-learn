#include "live_common.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <cms/gateway/routes.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/submission.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

constexpr std::size_t MAX_SOURCE_BYTES = 1048576;
constexpr std::string_view SUBMISSION_TOPIC_PREFIX = "cms.judge.events.submission.";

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

class LiveSubmissionClient final : public SubmissionClient {
 public:
  LiveSubmissionClient(SharedChannels channels, BankClient& bank, TaskMetadataCache* cache)
      : channels_(std::move(channels)),
        stub_(cms::v1::SubmissionService::NewStub(channels_.submission)),
        bank_(&bank),
        cache_(cache) {}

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
    TaskMetadata metadata;
    bool resolved_from_cache = false;
    if (cache_ != nullptr) {
      if (auto cached = cache_->find(task_slug); cached.has_value()) {
        metadata = *cached;
        resolved_from_cache = true;
      }
    }
    if (!resolved_from_cache) {
      auto task = co_await bank_->get_task(actor, task_slug, "en");
      if (!task.has_value()) {
        co_return std::unexpected(task.error());
      }
      if (task->task_id.empty()) {
        co_return std::unexpected(Error::make(ErrorCode::not_found, "task not found"));
      }
      metadata.task_id = task->task_id;
      metadata.task_version = task->task_version;
      if (cache_ != nullptr && metadata.task_version > 0) {
        cache_->remember(task_slug, metadata);
      }
    }
    cms::v1::CreateSubmissionRequest request;
    request.set_idempotency_key(scoped_idempotency_key(actor, idempotency_key));
    request.mutable_task_ref()->set_task_id(metadata.task_id);
    request.mutable_task_ref()->set_task_version(metadata.task_version);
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
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncCreateSubmission(&context, request, cq);
        });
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
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncGetSubmission(&context, request, cq);
        });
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
    mapped.last_seq = response.last_seq();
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
  TaskMetadataCache* cache_;
};

}  // namespace

std::unique_ptr<SubmissionClient> make_live_submission_client(const SharedChannels& channels,
                                                              BankClient& bank,
                                                              TaskMetadataCache* cache) {
  return std::make_unique<LiveSubmissionClient>(channels, bank, cache);
}

}  // namespace cms::gateway::live_detail
