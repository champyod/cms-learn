#include "live_common.hpp"

#include <string>
#include <string_view>
#include <utility>

#include <cms/gateway/routes.hpp>
#include <cms/rpc/status.hpp>
#include <cms/v1/auth.grpc.pb.h>

namespace cms::gateway::live_detail {
namespace {

bool is_auth_failure(const grpc::Status& status) {
  return status.error_code() == grpc::StatusCode::UNAUTHENTICATED ||
         status.error_code() == grpc::StatusCode::PERMISSION_DENIED;
}

bool is_csrf_reason(std::string_view reason) {
  return reason.find("csrf") != std::string_view::npos ||
         reason.find("origin") != std::string_view::npos ||
         reason.find("fetch_site") != std::string_view::npos ||
         reason.find("sec_fetch") != std::string_view::npos;
}

std::string idempotency_for(const RequestContext& context) {
  if (!context.idempotency_key.empty()) {
    return context.idempotency_key;
  }
  return current_request_id();
}

AuthOutcome failed_outcome(std::string message) {
  AuthOutcome outcome;
  outcome.error = std::move(message);
  return outcome;
}

class LiveAuthClient final : public AuthClient {
 public:
  LiveAuthClient(SharedChannels channels, std::string public_origin)
      : channels_(std::move(channels)),
        stub_(cms::v1::AuthService::NewStub(channels_.auth)),
        public_origin_(std::move(public_origin)) {}

  Task<Result<SessionActor>> verify_session(std::string_view session_token,
                                            const RequestContext& context) override {
    if (session_token.empty()) {
      co_return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid session"));
    }
    cms::v1::VerifyBrowserSessionResponse response;
    auto status = co_await verify_request(session_token, context, response);
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid session"));
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (!response.valid()) {
      const std::string& reason = response.failure_reason();
      if (is_csrf_reason(reason)) {
        co_return std::unexpected(
            Error::make(ErrorCode::permission_denied, "csrf: " + reason));
      }
      co_return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid session"));
    }
    SessionActor actor = actor_from_session(response.session(),
                                           std::string(session_token), std::string());
    if (response.session().rotation_recommended()) {
      auto rotated = co_await rotate_session(actor, context);
      if (!rotated.has_value()) {
        co_return std::unexpected(rotated.error());
      }
      actor = std::move(*rotated);
    }
    co_return actor;
  }

  Task<Result<SessionActor>> verify_api_token(std::string_view bearer_token) override {
    cms::v1::IntrospectApiCredentialRequest request;
    request.set_bearer_token(std::string(bearer_token));
    request.set_expected_kind(cms::v1::CREDENTIAL_KIND_UNSPECIFIED);
    cms::v1::IntrospectApiCredentialResponse response;
    CallContext context_holder;
    auto& context = context_holder.context();
    if (auto stamped = stamp_call(context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncIntrospectApiCredential(&context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return std::unexpected(
            Error::make(ErrorCode::permission_denied, "invalid API token"));
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (!response.active()) {
      co_return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid API token"));
    }
    const std::string stable =
        response.token_id().empty() ? "api:" + std::string(bearer_token)
                                    : "api:" + response.token_id();
    SessionActor actor =
        actor_from_actor_ref(response.actor(), std::string(bearer_token), stable);
    actor.credential_id = response.token_id();
    actor.display_name = response.display_name();
    actor.locale = response.preferred_locale() == cms::v1::LOCALE_TH ? "th" : "en";
    actor.has_step_up = false;
    static_cast<void>(co_await fill_identity(actor));
    co_return actor;
  }

  Task<Result<AuthOutcome>> password_sign_in(std::string_view email, std::string_view password,
                                             const RequestContext& context) override {
    cms::v1::CreateBrowserSessionRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_email(std::string(email));
    request.set_password(std::string(password));
    request.set_user_agent(context.user_agent);
    request.set_client_ip(context.client_ip);
    cms::v1::CreateBrowserSessionResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncCreateBrowserSession(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return failed_outcome("Sign-in failed");
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    AuthOutcome outcome;
    if (response.requires_totp()) {
      outcome.requires_totp = true;
      outcome.challenge_id = response.challenge_id();
      co_return outcome;
    }
    if (response.opaque_session_token().empty()) {
      co_return failed_outcome("Sign-in failed");
    }
    outcome.authenticated = true;
    outcome.actor = actor_from_session(response.session(), response.opaque_session_token(),
                                      response.csrf_token());
    co_return outcome;
  }

  Task<Result<AuthOutcome>> verify_totp(std::string_view challenge_id, std::string_view code,
                                        const RequestContext& context) override {
    cms::v1::VerifyTotpOrRecoveryRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_challenge_id(std::string(challenge_id));
    request.set_code(std::string(code));
    request.set_is_recovery_code(false);
    cms::v1::VerifyTotpOrRecoveryResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncVerifyTotpOrRecovery(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return failed_outcome("Verification failed");
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.opaque_session_token().empty()) {
      co_return failed_outcome("Verification failed");
    }
    AuthOutcome outcome;
    outcome.authenticated = true;
    outcome.actor = actor_from_session(response.session(), response.opaque_session_token(),
                                      response.csrf_token());
    co_return outcome;
  }

  Task<Result<PasskeyChallenge>> passkey_challenge(std::string_view email,
                                                   const RequestContext& context) override {
    cms::v1::BeginPasskeyAssertionRequest request;
    request.set_email(std::string(email));
    request.set_user_agent(context.user_agent);
    request.set_client_ip(context.client_ip);
    cms::v1::BeginPasskeyAssertionResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncBeginPasskeyAssertion(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    co_return PasskeyChallenge{response.public_key_options_json(), response.challenge_id()};
  }

  Task<Result<AuthOutcome>> passkey_finish(std::string_view credential_json,
                                           std::string_view challenge_id,
                                           const RequestContext& context) override {
    if (challenge_id.empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "passkey challenge is missing"));
    }
    cms::v1::VerifyPasskeyAssertionRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_assertion_json(std::string(credential_json));
    request.set_challenge_id(std::string(challenge_id));
    request.set_user_agent(context.user_agent);
    request.set_client_ip(context.client_ip);
    cms::v1::VerifyPasskeyAssertionResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncVerifyPasskeyAssertion(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return failed_outcome("Passkey verification failed");
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.opaque_session_token().empty()) {
      co_return failed_outcome("Passkey verification failed");
    }
    AuthOutcome outcome;
    outcome.authenticated = true;
    outcome.actor = actor_from_session(response.session(), response.opaque_session_token(),
                                      response.csrf_token());
    co_return outcome;
  }

  Task<Result<std::string>> oidc_authorize_url(std::string_view provider,
                                               const RequestContext& context) override {
    cms::v1::BeginOidcAuthorizeRequest request;
    request.set_provider_id(std::string(provider));
    request.set_redirect_uri(public_origin_ + "/auth/oidc/callback");
    request.set_client_ip(context.client_ip);
    request.set_user_agent(context.user_agent);
    cms::v1::BeginOidcAuthorizeResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncBeginOidcAuthorize(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.authorization_url().empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::internal, "auth returned an empty authorization URL"));
    }
    co_return response.authorization_url();
  }

  Task<Result<AuthOutcome>> oidc_callback(std::string_view code, std::string_view state,
                                          const RequestContext& context) override {
    cms::v1::ExchangeOidcCallbackRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_authorization_code(std::string(code));
    request.set_state(std::string(state));
    request.set_user_agent(context.user_agent);
    request.set_client_ip(context.client_ip);
    cms::v1::ExchangeOidcCallbackResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncExchangeOidcCallback(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return failed_outcome("Single sign-on failed");
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.opaque_session_token().empty()) {
      co_return failed_outcome("Single sign-on failed");
    }
    AuthOutcome outcome;
    outcome.authenticated = true;
    outcome.actor = actor_from_session(response.session(), response.opaque_session_token(),
                                      response.csrf_token());
    co_return outcome;
  }

  Task<Result<SessionActor>> step_up(std::string_view session_token, std::string_view code,
                                     const RequestContext& context) override {
    auto verified = co_await verify_session(session_token, context);
    if (!verified.has_value()) {
      if (verified.error().code == ErrorCode::permission_denied) {
        co_return std::unexpected(
            Error::make(ErrorCode::permission_denied, "step-up code was not accepted"));
      }
      co_return std::unexpected(verified.error());
    }
    SessionActor actor = *verified;
    if (actor.stable_session_id.empty()) {
      co_return std::unexpected(Error::make(ErrorCode::permission_denied, "invalid session"));
    }
    cms::v1::ElevateStepUpRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_session_id(actor.stable_session_id);
    request.set_totp_code(std::string(code));
    cms::v1::ElevateStepUpResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncElevateStepUp(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      if (is_auth_failure(status)) {
        co_return std::unexpected(
            Error::make(ErrorCode::permission_denied, "step-up code was not accepted"));
      }
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    actor.has_step_up = true;
    if (!response.rotated_session_token().empty()) {
      actor.session_token = response.rotated_session_token();
    }
    if (!response.rotated_csrf_token().empty()) {
      actor.csrf_token = response.rotated_csrf_token();
    }
    co_return actor;
  }

  Task<Result<bool>> sign_out(std::string_view session_token,
                              const RequestContext& context) override {
    if (session_token.empty()) {
      co_return true;
    }
    RequestContext verify_context = context;
    verify_context.is_state_changing = false;
    cms::v1::VerifyBrowserSessionResponse verified;
    const auto verify_status = co_await verify_request(session_token, verify_context, verified);
    if (!verify_status.ok() || !verified.valid() ||
        verified.session().session_id().empty()) {
      co_return true;
    }
    SessionActor actor = actor_from_session(verified.session(), std::string(session_token),
                                            std::string());
    cms::v1::RevokeBrowserSessionRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_session_id(verified.session().session_id());
    request.set_revoke_entire_family(false);
    cms::v1::RevokeBrowserSessionResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncRevokeBrowserSession(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    co_return true;
  }

 private:
  Task<grpc::Status> verify_request(std::string_view session_token,
                                    const RequestContext& context,
                                    cms::v1::VerifyBrowserSessionResponse& response) {
    cms::v1::VerifyBrowserSessionRequest request;
    request.set_opaque_session_token(std::string(session_token));
    request.set_csrf_token(context.csrf_token);
    request.set_sec_fetch_site(context.sec_fetch_site);
    request.set_origin(context.origin);
    request.set_is_state_changing(context.is_state_changing);
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth", service_subject());
        !stamped) {
      co_return grpc::Status(grpc::StatusCode::INTERNAL, stamped.error().message);
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncVerifyBrowserSession(&grpc_context, request, cq);
        });
    co_return status;
  }

  Task<Result<SessionActor>> rotate_session(const SessionActor& actor,
                                            const RequestContext& context) {
    cms::v1::RotateBrowserSessionRequest request;
    request.set_idempotency_key(idempotency_for(context));
    request.set_opaque_session_token(actor.session_token);
    request.set_privilege_change(false);
    request.set_user_agent(context.user_agent);
    request.set_client_ip(context.client_ip);
    cms::v1::RotateBrowserSessionResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth",
                                  subject_for(actor));
        !stamped) {
      co_return std::unexpected(stamped.error());
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncRotateBrowserSession(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      co_return std::unexpected(cms::rpc::from_grpc_status(status));
    }
    if (response.grace_window_hit()) {
      co_return actor;
    }
    if (response.opaque_session_token().empty()) {
      co_return std::unexpected(
          Error::make(ErrorCode::internal, "auth returned an empty rotated session token"));
    }
    SessionActor rotated = actor;
    if (response.session().session_id().empty()) {
      rotated.session_token = response.opaque_session_token();
      if (!response.csrf_token().empty()) {
        rotated.csrf_token = response.csrf_token();
      }
      co_return rotated;
    }
    rotated = actor_from_session(response.session(), response.opaque_session_token(),
                                 response.csrf_token());
    co_return rotated;
  }

  Task<bool> fill_identity(SessionActor& actor) {
    if (!actor.display_name.empty() || actor.principal_id.empty()) {
      co_return true;
    }
    cms::v1::ResolvePrincipalRequest request;
    request.set_principal_id(actor.principal_id);
    cms::v1::ResolvePrincipalResponse response;
    CallContext grpc_context_holder;
    auto& grpc_context = grpc_context_holder.context();
    if (auto stamped = stamp_call(grpc_context, *channels_.assertions, "auth",
                                  subject_for(actor));
        !stamped) {
      co_return false;
    }
    const auto status = co_await async_unary(
        *channels_.async, response,
        [&](grpc::CompletionQueue* cq) {
          return stub_->PrepareAsyncResolvePrincipal(&grpc_context, request, cq);
        });
    if (!status.ok()) {
      co_return false;
    }
    if (!response.display_name().empty()) {
      actor.display_name = response.display_name();
    }
    actor.locale = response.preferred_locale() == cms::v1::LOCALE_TH ? "th" : "en";
    co_return true;
  }

  SharedChannels channels_;
  std::unique_ptr<cms::v1::AuthService::Stub> stub_;
  std::string public_origin_;
};

}  // namespace

std::unique_ptr<AuthClient> make_live_auth_client(const SharedChannels& channels,
                                                  std::string public_origin) {
  return std::make_unique<LiveAuthClient>(channels, std::move(public_origin));
}

}  // namespace cms::gateway::live_detail
