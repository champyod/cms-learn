#include "live_common.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/authz/policy.hpp>
#include <cms/gateway/routes.hpp>
#include <cms/rpc/assertion.hpp>

namespace cms::gateway::live_detail {
namespace {

bool is_admin_capability(std::string_view name) {
  return name == "settings:read" || name == "settings:write" ||
         name == "settings:secret_write" || name == "audit:read" || name == "infra:read" ||
         name == "infra:write" || name == "user:read" || name == "user:write" ||
         name == "user:approve" || name == "schema:apply";
}

bool is_thai_tag(std::string_view locale) {
  return locale.size() >= 2 && (locale[0] == 't' || locale[0] == 'T') &&
         (locale[1] == 'h' || locale[1] == 'H');
}

}  // namespace

CallContext::CallContext() : context_(std::make_shared<grpc::ClientContext>()) {
  token_ = current_cancel_token();
  if (!token_) {
    return;
  }
  std::weak_ptr<grpc::ClientContext> weak = context_;
  hook_id_ = token_->add_hook([weak]() {
    if (auto context = weak.lock(); context) {
      context->TryCancel();
    }
  });
  if (hook_id_ == 0) {
    context_->TryCancel();
  }
}

CallContext::~CallContext() {
  if (token_ && hook_id_ != 0) {
    token_->remove_hook(hook_id_);
  }
}

std::string rfc3339_from_timestamp(const google::protobuf::Timestamp& timestamp) {
  if (timestamp.seconds() <= 0) {
    return {};
  }
  const auto epoch = static_cast<std::time_t>(timestamp.seconds());
  std::tm utc{};
  if (gmtime_r(&epoch, &utc) == nullptr) {
    return {};
  }
  char buffer[32];
  if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) {
    return {};
  }
  return std::string(buffer);
}

ActorKind gateway_actor_kind(cms::v1::ActorKind kind) {
  switch (kind) {
    case cms::v1::ACTOR_KIND_ADMIN:
      return ActorKind::admin;
    case cms::v1::ACTOR_KIND_TEACHER:
      return ActorKind::teacher;
    case cms::v1::ACTOR_KIND_SERVICE:
      return ActorKind::service;
    case cms::v1::ACTOR_KIND_LEARNER:
    default:
      return ActorKind::learner;
  }
}

std::string assertion_actor_kind(ActorKind kind) {
  switch (kind) {
    case ActorKind::admin:
      return "admin";
    case ActorKind::teacher:
      return "teacher";
    case ActorKind::service:
      return "service";
    case ActorKind::learner:
    default:
      return "learner";
  }
}

std::string account_role_token(cms::v1::AccountRole role) {
  switch (role) {
    case cms::v1::ACCOUNT_ROLE_ADMIN:
      return "admin";
    case cms::v1::ACCOUNT_ROLE_TEACHER:
      return "teacher";
    case cms::v1::ACCOUNT_ROLE_LEARNER:
      return "learner";
    default:
      return {};
  }
}

std::string account_status_token(cms::v1::PrincipalStatus status) {
  switch (status) {
    case cms::v1::PRINCIPAL_STATUS_PENDING:
      return "pending_approval";
    case cms::v1::PRINCIPAL_STATUS_ACTIVE:
      return "active";
    case cms::v1::PRINCIPAL_STATUS_SUSPENDED:
      return "suspended";
    case cms::v1::PRINCIPAL_STATUS_CLOSED:
      return "closed";
    default:
      return "unknown";
  }
}

std::string classroom_role_token(cms::v1::ClassroomRole role, ActorKind fallback) {
  switch (role) {
    case cms::v1::CLASSROOM_ROLE_OWNER:
    case cms::v1::CLASSROOM_ROLE_TEACHER:
      return "teacher";
    case cms::v1::CLASSROOM_ROLE_LEARNER:
      return "learner";
    default:
      return fallback == ActorKind::teacher || fallback == ActorKind::admin ? "teacher"
                                                                           : "learner";
  }
}

std::string late_policy_token(cms::v1::LatePolicyKind policy) {
  switch (policy) {
    case cms::v1::LATE_POLICY_KIND_ALLOW_FULL:
      return "on_time";
    case cms::v1::LATE_POLICY_KIND_PENALTY_PER_DAY:
      return "penalty";
    case cms::v1::LATE_POLICY_KIND_DISALLOW:
      return "no_late";
    default:
      return "on_time";
  }
}

std::string submission_state_token(cms::v1::SubmissionStatus status) {
  switch (status) {
    case cms::v1::SUBMISSION_STATUS_QUEUED:
      return "queued";
    case cms::v1::SUBMISSION_STATUS_COMPILING:
    case cms::v1::SUBMISSION_STATUS_RUNNING:
      return "running";
    case cms::v1::SUBMISSION_STATUS_FINISHED:
      return "finished";
    case cms::v1::SUBMISSION_STATUS_SYSTEM_FAILED:
      return "failed";
    default:
      return "queued";
  }
}

std::string verdict_token(cms::v1::Verdict verdict) {
  switch (verdict) {
    case cms::v1::VERDICT_OK:
      return "ok";
    case cms::v1::VERDICT_WRONG_ANSWER:
      return "wrong_answer";
    case cms::v1::VERDICT_WRONG_FORMAT:
      return "wrong_format";
    case cms::v1::VERDICT_PARTIALLY_CORRECT:
      return "partially_correct";
    case cms::v1::VERDICT_TIME_LIMIT_EXCEEDED:
      return "time_limit_exceeded";
    case cms::v1::VERDICT_MEMORY_LIMIT_EXCEEDED:
      return "memory_limit_exceeded";
    case cms::v1::VERDICT_RUNTIME_ERROR:
      return "runtime_error";
    case cms::v1::VERDICT_COMPILATION_ERROR:
      return "compilation_error";
    case cms::v1::VERDICT_OUTPUT_LIMIT_EXCEEDED:
      return "output_limit_exceeded";
    case cms::v1::VERDICT_SECURITY_VIOLATION:
      return "security_violation";
    case cms::v1::VERDICT_CHECK_FAILED:
      return "check_failed";
    case cms::v1::VERDICT_SYSTEM_FAILED:
      return "system_failed";
    default:
      return "pending";
  }
}

std::string judge_event_kind_token(cms::v1::JudgeEventKind kind) {
  switch (kind) {
    case cms::v1::JUDGE_EVENT_KIND_COMPILING:
      return "compiling";
    case cms::v1::JUDGE_EVENT_KIND_COMPILED:
      return "compiled";
    case cms::v1::JUDGE_EVENT_KIND_TEST_FINISHED:
      return "test_finished";
    case cms::v1::JUDGE_EVENT_KIND_SUBTASK_FINISHED:
      return "subtask_finished";
    case cms::v1::JUDGE_EVENT_KIND_RUN_FINISHED:
      return "run_finished";
    case cms::v1::JUDGE_EVENT_KIND_SYSTEM_FAILED:
      return "system_failed";
    default:
      return {};
  }
}

std::string locale_token(const std::string& locale) { return is_thai_tag(locale) ? "th" : "en"; }

cms::v1::Locale proto_locale(std::string_view locale) {
  return is_thai_tag(locale) ? cms::v1::LOCALE_TH : cms::v1::LOCALE_EN;
}

std::vector<std::string> capability_names(
    const google::protobuf::RepeatedField<int>& capabilities) {
  std::vector<std::string> names;
  for (const int raw : capabilities) {
    const int index = raw - 1;
    if (index < 0 || static_cast<std::size_t>(index) >= cms::authz::CAPABILITY_TABLE.size()) {
      continue;
    }
    names.emplace_back(cms::authz::CAPABILITY_TABLE[static_cast<std::size_t>(index)].name);
  }
  return names;
}

cms::rpc::AssertionSubject service_subject() {
  cms::rpc::AssertionSubject subject;
  subject.sub = "gateway";
  subject.actor_kind = "service";
  return subject;
}

cms::rpc::AssertionSubject subject_for(const SessionActor& actor) {
  cms::rpc::AssertionSubject subject;
  subject.sub = actor.principal_id;
  subject.actor_kind = assertion_actor_kind(actor.kind);
  subject.session_id = actor.session_id;
  subject.credential_id = actor.credential_id;
  const bool admin_elevated = actor.kind == ActorKind::admin && actor.has_step_up;
  for (const std::string& capability : actor.capabilities) {
    if (is_admin_capability(capability) && !admin_elevated) {
      continue;
    }
    subject.caps.push_back(capability);
  }
  return subject;
}

cms::rpc::OutgoingCallOptions call_options(std::string_view target_service,
                                           cms::rpc::AssertionSubject subject) {
  cms::rpc::OutgoingCallOptions options;
  options.target_service = std::string(target_service);
  options.subject = std::move(subject);
  options.request_id = current_request_id();
  return options;
}

std::string scoped_idempotency_key(const SessionActor& actor, std::string_view client_key) {
  if (client_key.empty()) {
    return current_request_id();
  }
  std::string scoped = actor.principal_id;
  scoped.push_back(':');
  scoped.append(client_key);
  constexpr std::size_t MAX_IDEMPOTENCY_KEY_BYTES = 256;
  if (scoped.size() <= MAX_IDEMPOTENCY_KEY_BYTES) {
    return scoped;
  }
  std::uint64_t hash = 1469598103934665603ULL;
  for (const char character : scoped) {
    hash ^= static_cast<unsigned char>(character);
    hash *= 1099511628211ULL;
  }
  static constexpr char HEX[] = "0123456789abcdef";
  std::string digest(16, '0');
  for (std::size_t index = digest.size(); index > 0; --index) {
    digest[index - 1] = HEX[hash & 0xFU];
    hash >>= 4U;
  }
  std::string bounded = actor.principal_id;
  bounded += ":h";
  bounded += digest;
  return bounded;
}

Result<void> stamp_call(grpc::ClientContext& context, cms::rpc::AssertionProvider& provider,
                        std::string_view target_service, cms::rpc::AssertionSubject subject) {
  if (const auto token = current_cancel_token(); token && token->is_cancelled()) {
    return std::unexpected(
        Error::make(ErrorCode::unavailable, "gateway is shutting down"));
  }
  context.set_deadline(std::chrono::system_clock::now() +
                       std::chrono::seconds(DEFAULT_RPC_DEADLINE_SECONDS));
  auto options = call_options(target_service, std::move(subject));
  if (auto stamped = cms::rpc::stamp_outgoing_metadata(context, provider, options); !stamped) {
    return std::unexpected(stamped.error());
  }
  return {};
}

SessionActor actor_from_session(const cms::v1::SessionContext& session,
                                std::string session_token, std::string csrf_token) {
  SessionActor actor = actor_from_actor_ref(session.actor(), std::move(session_token),
                                            session.session_id());
  actor.session_id = session.session_id();
  actor.display_name = session.display_name().empty() ? actor.principal_id : session.display_name();
  actor.locale = session.preferred_locale() == cms::v1::LOCALE_TH ? "th" : "en";
  if (session.csrf_token().empty()) {
    actor.csrf_token = std::move(csrf_token);
  } else {
    actor.csrf_token = session.csrf_token();
  }
  if (session.step_up_expires_at().seconds() > 0) {
    actor.has_step_up = static_cast<std::int64_t>(std::time(nullptr)) <
                        session.step_up_expires_at().seconds();
  }
  return actor;
}

SessionActor actor_from_actor_ref(const cms::v1::ActorRef& ref, std::string session_token,
                                  std::string stable_session_id) {
  SessionActor actor;
  actor.principal_id = ref.id();
  actor.kind = gateway_actor_kind(ref.kind());
  actor.organization_id = ref.organization_id();
  actor.capabilities = capability_names(ref.capabilities());
  actor.session_token = std::move(session_token);
  actor.stable_session_id = std::move(stable_session_id);
  actor.has_step_up = ref.step_up_elevated();
  return actor;
}

}  // namespace cms::gateway::live_detail
