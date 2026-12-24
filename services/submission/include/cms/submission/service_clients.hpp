#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/submission/submission_store.hpp>
#include <cms/v1/bank.grpc.pb.h>
#include <cms/v1/classroom.grpc.pb.h>

namespace cms::submission {

/// @brief Task data the submission service needs from Bank to freeze grading inputs.
struct TaskGrading {
  GradingInputs grading;
  std::vector<cms::judge::wire::LanguageId> allowed_languages;
};

/// @brief Fetches the immutable grading inputs for a task version from Bank over mTLS.
class BankGradingSource {
 public:
  virtual ~BankGradingSource() = default;
  [[nodiscard]] virtual auto fetch_grading(const cms::judge::wire::TaskVersionRef& task_ref,
                                           std::string_view request_id,
                                           std::string_view traceparent)
      -> Result<TaskGrading> = 0;
};

/// @brief Classroom's server-UTC answer to whether a learner may submit now.
struct ClassroomEligibility {
  bool allowed{false};
  bool in_olympiad_window{false};
  std::string denial_code;
};

/// @brief Checks olympiad timer, accommodation extra time, and late policy in Classroom.
class ClassroomEligibilitySource {
 public:
  virtual ~ClassroomEligibilitySource() = default;
  [[nodiscard]] virtual auto check_eligibility(std::string_view classroom_id,
                                               std::string_view assignment_id,
                                               std::string_view principal_id,
                                               std::string_view request_id,
                                               std::string_view traceparent)
      -> Result<ClassroomEligibility> = 0;
};

/// @brief Bank GetTask client authenticated with a cms-submission service assertion.
class GrpcBankGradingSource final : public BankGradingSource {
 public:
  GrpcBankGradingSource(std::shared_ptr<grpc::Channel> channel,
                        std::shared_ptr<cms::rpc::AssertionProvider> provider);

  [[nodiscard]] auto fetch_grading(const cms::judge::wire::TaskVersionRef& task_ref,
                                   std::string_view request_id, std::string_view traceparent)
      -> Result<TaskGrading> override;

 private:
  std::shared_ptr<cms::rpc::AssertionProvider> provider_;
  std::unique_ptr<cms::v1::BankService::Stub> stub_;
};

/// @brief Classroom GetSubmissionEligibility client authenticated as cms-submission.
class GrpcClassroomEligibilitySource final : public ClassroomEligibilitySource {
 public:
  GrpcClassroomEligibilitySource(std::shared_ptr<grpc::Channel> channel,
                                 std::shared_ptr<cms::rpc::AssertionProvider> provider);

  [[nodiscard]] auto check_eligibility(std::string_view classroom_id,
                                       std::string_view assignment_id,
                                       std::string_view principal_id,
                                       std::string_view request_id,
                                       std::string_view traceparent)
      -> Result<ClassroomEligibility> override;

 private:
  std::shared_ptr<cms::rpc::AssertionProvider> provider_;
  std::unique_ptr<cms::v1::ClassroomService::Stub> stub_;
};

/// @brief Converts an https://host:port endpoint into the host:port target gRPC channels take.
[[nodiscard]] auto endpoint_to_grpc_target(std::string_view endpoint) -> Result<std::string>;

}  // namespace cms::submission
