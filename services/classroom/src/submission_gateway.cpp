#include "submission_gateway.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <cms/rpc/status.hpp>
#include <cms/v1/submission.grpc.pb.h>

namespace cms::classroom {
namespace {

constexpr std::int32_t LIST_PAGE_SIZE = 200;

auto language_from_proto(cms::v1::LanguageId language) -> Result<SourceLanguage> {
  switch (language) {
    case cms::v1::LANGUAGE_ID_C17:
      return SourceLanguage::c;
    case cms::v1::LANGUAGE_ID_CPP11:
    case cms::v1::LANGUAGE_ID_CPP14:
    case cms::v1::LANGUAGE_ID_CPP17:
    case cms::v1::LANGUAGE_ID_CPP20:
    case cms::v1::LANGUAGE_ID_CPP23:
      return SourceLanguage::cpp;
    case cms::v1::LANGUAGE_ID_PYTHON3_CPYTHON:
    case cms::v1::LANGUAGE_ID_PYTHON3_PYPY:
      return SourceLanguage::python;
    case cms::v1::LANGUAGE_ID_JAVA_LTS:
      return SourceLanguage::java;
    case cms::v1::LANGUAGE_ID_RUST:
      return SourceLanguage::rust;
    case cms::v1::LANGUAGE_ID_UNSPECIFIED:
    default:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "submission has an unspecified language"));
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "submission has an unknown language"));
}

auto language_allowed(SourceLanguage language, std::span<const SourceLanguage> allowed) -> bool {
  if (allowed.empty()) {
    return true;
  }
  for (const auto entry : allowed) {
    if (entry == language || (entry == SourceLanguage::cpp && language == SourceLanguage::c) ||
        (entry == SourceLanguage::c && language == SourceLanguage::cpp)) {
      return true;
    }
  }
  return false;
}

}  // namespace

GrpcSubmissionGateway::GrpcSubmissionGateway(std::shared_ptr<grpc::Channel> channel,
                                             std::shared_ptr<rpc::AssertionProvider> provider,
                                             rpc::OutgoingCallOptions options,
                                             std::chrono::milliseconds rpc_deadline,
                                             SubmissionFetchLimits limits)
    : channel_(std::move(channel)),
      provider_(std::move(provider)),
      options_(std::move(options)),
      rpc_deadline_(rpc_deadline),
      limits_(limits) {}

auto GrpcSubmissionGateway::fetch_assignment_sources(
    std::string_view classroom_id, std::string_view assignment_id,
    std::span<const SourceLanguage> languages,
    std::chrono::steady_clock::time_point run_deadline) -> Result<CohortFetchOutcome> {
  if (channel_ == nullptr || provider_ == nullptr || rpc_deadline_.count() <= 0 ||
      limits_.max_sources == 0 || limits_.max_source_bytes == 0 ||
      limits_.max_total_bytes == 0) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "submission gateway is not configured"));
  }
  const auto run_deadline_hit = [&]() noexcept {
    return run_deadline != std::chrono::steady_clock::time_point::max() &&
           std::chrono::steady_clock::now() >= run_deadline;
  };
  const auto deadline_outcome = [&]() {
    CohortFetchOutcome capped;
    capped.deadline_exceeded = true;
    capped.deadline_message = "similarity run deadline exceeded while fetching sources";
    return capped;
  };
  struct RpcDeadline {
    std::chrono::steady_clock::duration wait{};
    bool capped_by_run_deadline{false};
    bool run_budget_exhausted{false};
  };
  const auto plan_rpc_deadline = [&]() -> RpcDeadline {
    RpcDeadline plan{.wait = rpc_deadline_};
    if (run_deadline == std::chrono::steady_clock::time_point::max()) {
      return plan;
    }
    const auto remaining = run_deadline - std::chrono::steady_clock::now();
    if (remaining <= std::chrono::steady_clock::duration::zero()) {
      plan.run_budget_exhausted = true;
      return plan;
    }
    if (remaining <= rpc_deadline_) {
      plan.wait = remaining;
      plan.capped_by_run_deadline = true;
    }
    return plan;
  };
  const auto apply_rpc_deadline = [](grpc::ClientContext& context, const RpcDeadline& plan) {
    const auto wait = std::chrono::duration_cast<std::chrono::system_clock::duration>(plan.wait);
    context.set_deadline(std::chrono::system_clock::now() + wait);
  };
  const auto timed_out = [this]() -> Error {
    return Error::make(ErrorCode::unavailable,
                       "submission service deadline exceeded after " +
                           std::to_string(rpc_deadline_.count()) + "ms");
  };
  const auto failure = [&](const grpc::Status& status) -> Error {
    if (status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED) {
      return timed_out();
    }
    return rpc::from_grpc_status(status);
  };
  auto stub = cms::v1::SubmissionService::NewStub(channel_);

  std::vector<cms::v1::SubmissionDetail> matched;
  std::string page_token;
  for (;;) {
    const auto deadline = plan_rpc_deadline();
    if (deadline.run_budget_exhausted) {
      return deadline_outcome();
    }
    cms::v1::ListSubmissionsRequest request;
    request.set_classroom_id(std::string{classroom_id});
    request.set_assignment_id(std::string{assignment_id});
    request.mutable_page()->set_page_size(LIST_PAGE_SIZE);
    request.mutable_page()->set_page_token(page_token);
    cms::v1::ListSubmissionsResponse response;
    grpc::ClientContext context;
    if (auto stamped = rpc::stamp_outgoing_metadata(context, *provider_, options_);
        !stamped.has_value()) {
      return std::unexpected(stamped.error());
    }
    apply_rpc_deadline(context, deadline);
    const auto status = stub->ListSubmissions(&context, request, &response);
    if (!status.ok()) {
      // A run-capped RPC can report DEADLINE_EXCEEDED just before the steady clock does.
      if (run_deadline_hit() ||
          (deadline.capped_by_run_deadline &&
           status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED)) {
        return deadline_outcome();
      }
      return std::unexpected(failure(status));
    }
    if (run_deadline_hit()) {
      return deadline_outcome();
    }
    for (const auto& detail : response.submissions()) {
      auto language = language_from_proto(detail.language());
      if (!language.has_value()) {
        return std::unexpected(language.error());
      }
      if (!language_allowed(*language, languages)) {
        continue;
      }
      matched.push_back(detail);
      if (matched.size() > limits_.max_sources) {
        CohortFetchOutcome capped;
        capped.limit_exceeded = true;
        capped.limit_message = "similarity cohort exceeds the " +
                               std::to_string(limits_.max_sources) + "-source limit";
        return capped;
      }
    }
    if (!response.page_info().has_more() || response.page_info().next_page_token().empty()) {
      break;
    }
    page_token = response.page_info().next_page_token();
  }

  CohortFetchOutcome out;
  for (const auto& detail : matched) {
    const auto deadline = plan_rpc_deadline();
    if (deadline.run_budget_exhausted) {
      return deadline_outcome();
    }
    auto language = language_from_proto(detail.language());
    if (!language.has_value()) {
      return std::unexpected(language.error());
    }
    cms::v1::GetSubmissionRequest request;
    request.set_submission_id(detail.submission_id());
    request.set_include_source(true);
    cms::v1::GetSubmissionResponse response;
    grpc::ClientContext context;
    if (auto stamped = rpc::stamp_outgoing_metadata(context, *provider_, options_);
        !stamped.has_value()) {
      return std::unexpected(stamped.error());
    }
    apply_rpc_deadline(context, deadline);
    const auto status = stub->GetSubmission(&context, request, &response);
    if (!status.ok()) {
      if (run_deadline_hit() ||
          (deadline.capped_by_run_deadline &&
           status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED)) {
        return deadline_outcome();
      }
      return std::unexpected(failure(status));
    }
    if (run_deadline_hit()) {
      return deadline_outcome();
    }
    const std::size_t source_bytes = response.source_bytes().size();
    if (source_bytes > limits_.max_source_bytes) {
      CohortFetchOutcome capped;
      capped.limit_exceeded = true;
      capped.limit_message = "similarity source exceeds the " +
                             std::to_string(limits_.max_source_bytes) +
                             "-byte per-source limit";
      return capped;
    }
    if (source_bytes > limits_.max_total_bytes - out.total_bytes) {
      CohortFetchOutcome capped;
      capped.limit_exceeded = true;
      capped.limit_message = "similarity cohort sources exceed the " +
                             std::to_string(limits_.max_total_bytes) + "-byte limit";
      return capped;
    }
    out.total_bytes += source_bytes;
    out.sources.push_back(SubmissionSource{
        .submission_id = detail.submission_id(),
        .principal_id = detail.principal_id(),
        .language = *language,
        .source = std::move(*response.mutable_source_bytes()),
    });
  }
  return out;
}

}  // namespace cms::classroom
