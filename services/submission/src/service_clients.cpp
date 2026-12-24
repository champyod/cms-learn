#include <cms/submission/service_clients.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <cms/rpc/status.hpp>
#include <cms/submission/proto_mapping.hpp>

namespace cms::submission {
namespace {

constexpr std::string_view SUBMISSION_SERVICE_SUBJECT = "cms-submission";

auto make_call_options(std::string_view target, std::vector<std::string> caps,
                       std::string_view request_id, std::string_view traceparent)
    -> cms::rpc::OutgoingCallOptions {
  auto options = cms::rpc::OutgoingCallOptions{};
  options.target_service = std::string{target};
  options.subject.sub = std::string{SUBMISSION_SERVICE_SUBJECT};
  options.subject.actor_kind = "service";
  options.subject.caps = std::move(caps);
  options.request_id = std::string{request_id};
  options.traceparent = std::string{traceparent};
  return options;
}

auto set_deadline(grpc::ClientContext& context) -> void {
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
}

auto grading_from_detail(const cms::v1::TaskDetail& detail) -> Result<GradingInputs> {
  if (!detail.has_summary()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "bank returned a task without its summary"));
  }
  // TaskDetail has no compile/output/binary limits; the GradingInputs defaults stay in force.
  auto grading = GradingInputs{};
  auto task_kind = to_wire_task_kind(detail.summary().task_kind());
  if (!task_kind.has_value()) {
    return std::unexpected(task_kind.error());
  }
  auto checker_kind = to_wire_checker_kind(detail.checker_kind());
  if (!checker_kind.has_value()) {
    return std::unexpected(checker_kind.error());
  }
  grading.task_kind = *task_kind;
  grading.checker_kind = *checker_kind;
  if (detail.time_limit_ms() > 0) {
    grading.time_limit_ms = detail.time_limit_ms();
  }
  if (detail.memory_used_limit_mb() > 0) {
    grading.memory_used_limit_mb = detail.memory_used_limit_mb();
  }
  if (detail.memory_reserved_limit_mb() >= grading.memory_used_limit_mb) {
    grading.memory_reserved_limit_mb = detail.memory_reserved_limit_mb();
  }
  const auto& archive = detail.archive_ref();
  grading.task_archive_ref = cms::judge::wire::ObjectRef{
      .bucket = archive.bucket(),
      .key = archive.key(),
      .sha256_hex = archive.sha256_hex(),
      .size_bytes = archive.size_bytes(),
  };
  return grading;
}

}  // namespace

auto endpoint_to_grpc_target(std::string_view endpoint) -> Result<std::string> {
  const auto scheme_end = endpoint.find("://");
  if (scheme_end == std::string_view::npos) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "service endpoint has no scheme"));
  }
  const auto scheme = endpoint.substr(0, scheme_end);
  if (scheme != "https" && scheme != "http") {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "service endpoint scheme must be http or https"));
  }
  auto rest = endpoint.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  if (slash != std::string_view::npos) {
    rest = rest.substr(0, slash);
  }
  if (rest.empty() || rest.find('@') != std::string_view::npos) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "service endpoint host is invalid"));
  }
  return std::string{rest};
}

GrpcBankGradingSource::GrpcBankGradingSource(std::shared_ptr<grpc::Channel> channel,
                                             std::shared_ptr<cms::rpc::AssertionProvider> provider)
    : provider_(std::move(provider)), stub_(cms::v1::BankService::NewStub(std::move(channel))) {}

auto GrpcBankGradingSource::fetch_grading(const cms::judge::wire::TaskVersionRef& task_ref,
                                          std::string_view request_id,
                                          std::string_view traceparent) -> Result<TaskGrading> {
  if (task_ref.task_id.empty() || task_ref.task_version <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "task_ref is incomplete"));
  }
  grpc::ClientContext context;
  set_deadline(context);
  context.set_wait_for_ready(false);
  auto options = make_call_options("bank", {"content:read"}, request_id, traceparent);
  if (auto stamped = cms::rpc::stamp_outgoing_metadata(context, *provider_, options);
      !stamped.has_value()) {
    return std::unexpected(stamped.error());
  }
  auto request = cms::v1::GetTaskRequest{};
  request.mutable_ref()->set_task_id(task_ref.task_id);
  request.mutable_ref()->set_task_version(task_ref.task_version);
  request.set_locale(cms::v1::LOCALE_EN);
  auto response = cms::v1::GetTaskResponse{};
  const auto status = stub_->GetTask(&context, request, &response);
  if (!status.ok()) {
    return std::unexpected(cms::rpc::from_grpc_status(status));
  }
  if (!response.has_task()) {
    return std::unexpected(Error::make(ErrorCode::not_found, "bank returned no task detail"));
  }
  auto grading = grading_from_detail(response.task());
  if (!grading.has_value()) {
    return std::unexpected(grading.error());
  }
  auto result = TaskGrading{.grading = std::move(*grading), .allowed_languages = {}};
  for (const auto language : response.task().allowed_languages()) {
    auto mapped = to_wire_language(static_cast<cms::v1::LanguageId>(language));
    if (mapped.has_value()) {
      result.allowed_languages.push_back(*mapped);
    }
  }
  return result;
}

GrpcClassroomEligibilitySource::GrpcClassroomEligibilitySource(
    std::shared_ptr<grpc::Channel> channel, std::shared_ptr<cms::rpc::AssertionProvider> provider)
    : provider_(std::move(provider)),
      stub_(cms::v1::ClassroomService::NewStub(std::move(channel))) {}

auto GrpcClassroomEligibilitySource::check_eligibility(std::string_view classroom_id,
                                                       std::string_view assignment_id,
                                                       std::string_view principal_id,
                                                       std::string_view request_id,
                                                       std::string_view traceparent)
    -> Result<ClassroomEligibility> {
  grpc::ClientContext context;
  set_deadline(context);
  context.set_wait_for_ready(false);
  auto options = make_call_options("classroom", {"classroom:read"}, request_id, traceparent);
  if (auto stamped = cms::rpc::stamp_outgoing_metadata(context, *provider_, options);
      !stamped.has_value()) {
    return std::unexpected(stamped.error());
  }
  auto request = cms::v1::GetSubmissionEligibilityRequest{};
  request.set_classroom_id(std::string{classroom_id});
  request.set_assignment_id(std::string{assignment_id});
  request.set_principal_id(std::string{principal_id});
  auto response = cms::v1::GetSubmissionEligibilityResponse{};
  const auto status = stub_->GetSubmissionEligibility(&context, request, &response);
  if (!status.ok()) {
    return std::unexpected(cms::rpc::from_grpc_status(status));
  }
  return ClassroomEligibility{
      .allowed = response.allowed(),
      .in_olympiad_window = response.in_olympiad_window(),
      .denial_code = response.denial_code(),
  };
}

}  // namespace cms::submission
