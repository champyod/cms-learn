#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/gateway/backend.hpp>
#include <cms/gateway/judge_bridge.hpp>
#include <cms/gateway/task_cache.hpp>
#include <cms/gateway/worker_pool.hpp>
#include <cms/bus/nats_bus.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/auth.grpc.pb.h>
#include <cms/v1/classroom.grpc.pb.h>
#include <cms/v1/control.grpc.pb.h>
#include <cms/v1/judge.grpc.pb.h>
#include <cms/v1/submission.grpc.pb.h>

#include "grpc_async.hpp"

namespace cms::gateway::live_detail {

inline constexpr std::int64_t DEFAULT_RPC_DEADLINE_SECONDS = 10;
inline constexpr std::int64_t HEALTH_DEADLINE_MILLISECONDS = 1500;

/// @brief gRPC client context bound to the current worker task's cancellation token.
class CallContext {
 public:
  CallContext();
  ~CallContext();
  CallContext(const CallContext&) = delete;
  CallContext& operator=(const CallContext&) = delete;

  [[nodiscard]] grpc::ClientContext& context() noexcept { return *context_; }

 private:
  std::shared_ptr<grpc::ClientContext> context_;
  std::shared_ptr<CancelToken> token_;
  std::uint64_t hook_id_{0};
};

struct SharedChannels {
  std::shared_ptr<grpc::Channel> auth;
  std::shared_ptr<grpc::Channel> bank;
  std::shared_ptr<grpc::Channel> classroom;
  std::shared_ptr<grpc::Channel> submission;
  std::shared_ptr<grpc::Channel> control;
  std::shared_ptr<cms::rpc::AssertionProvider> assertions;
  std::shared_ptr<GrpcCompletionQueue> async;
};

[[nodiscard]] std::string rfc3339_from_timestamp(const google::protobuf::Timestamp& timestamp);

[[nodiscard]] ActorKind gateway_actor_kind(cms::v1::ActorKind kind);
[[nodiscard]] std::string assertion_actor_kind(ActorKind kind);
[[nodiscard]] std::string account_role_token(cms::v1::AccountRole role);
[[nodiscard]] std::string account_status_token(cms::v1::PrincipalStatus status);
[[nodiscard]] std::string classroom_role_token(cms::v1::ClassroomRole role, ActorKind fallback);
[[nodiscard]] std::string late_policy_token(cms::v1::LatePolicyKind policy);
[[nodiscard]] std::string submission_state_token(cms::v1::SubmissionStatus status);
[[nodiscard]] std::string verdict_token(cms::v1::Verdict verdict);
[[nodiscard]] std::string judge_event_kind_token(cms::v1::JudgeEventKind kind);
[[nodiscard]] std::string locale_token(const std::string& locale);
[[nodiscard]] cms::v1::Locale proto_locale(std::string_view locale);

[[nodiscard]] std::vector<std::string> capability_names(
    const google::protobuf::RepeatedField<int>& capabilities);
[[nodiscard]] cms::rpc::AssertionSubject service_subject();
[[nodiscard]] cms::rpc::AssertionSubject subject_for(const SessionActor& actor);
[[nodiscard]] cms::rpc::OutgoingCallOptions call_options(std::string_view target_service,
                                                         cms::rpc::AssertionSubject subject);
[[nodiscard]] std::string scoped_idempotency_key(const SessionActor& actor,
                                                 std::string_view client_key);
[[nodiscard]] Result<void> stamp_call(grpc::ClientContext& context,
                                      cms::rpc::AssertionProvider& provider,
                                      std::string_view target_service,
                                      cms::rpc::AssertionSubject subject);
[[nodiscard]] SessionActor actor_from_session(const cms::v1::SessionContext& session,
                                              std::string session_token, std::string csrf_token);
[[nodiscard]] SessionActor actor_from_actor_ref(const cms::v1::ActorRef& actor,
                                                std::string session_token,
                                                std::string stable_session_id);

[[nodiscard]] std::unique_ptr<AuthClient> make_live_auth_client(
    const SharedChannels& channels, std::string public_origin);
[[nodiscard]] std::unique_ptr<BankClient> make_live_bank_client(const SharedChannels& channels,
                                                                TaskMetadataCache* cache);
[[nodiscard]] std::unique_ptr<ClassroomClient> make_live_classroom_client(
    const SharedChannels& channels);
[[nodiscard]] std::unique_ptr<SubmissionClient> make_live_submission_client(
    const SharedChannels& channels, BankClient& bank, TaskMetadataCache* cache);
[[nodiscard]] std::unique_ptr<AdminClient> make_live_admin_client(const SharedChannels& channels);
[[nodiscard]] std::shared_ptr<JudgeEventSource> make_nats_judge_source(
    std::shared_ptr<cms::bus::ConsumerTransport> transport, std::string durable);

/// @brief Watches control cache invalidation events and invalidates the task metadata cache.
class ControlInvalidationWatcher {
 public:
  ControlInvalidationWatcher(std::shared_ptr<cms::bus::ConsumerTransport> transport,
                             std::string durable,
                             std::shared_ptr<TaskMetadataCache> cache);
  ~ControlInvalidationWatcher();
  ControlInvalidationWatcher(const ControlInvalidationWatcher&) = delete;
  ControlInvalidationWatcher& operator=(const ControlInvalidationWatcher&) = delete;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cms::gateway::live_detail
