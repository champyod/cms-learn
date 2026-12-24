#include <cms/auth/auth_grpc_service.hpp>

#include <initializer_list>
#include <optional>
#include <string>

#include <cms/auth/challenge_store.hpp>
#include <cms/auth/idempotency.hpp>
#include <cms/auth/oidc_client.hpp>
#include <cms/auth/uuid.hpp>
#include <cms/rpc/status.hpp>

#include "flow_util.hpp"
#include "grpc_conv.hpp"

namespace cms::auth {
namespace {

auto optional_ip(const std::string& ip) -> std::optional<std::string_view> {
  return ip.empty() ? std::nullopt : std::optional<std::string_view>(ip);
}

auto request_digest(std::initializer_list<std::string_view> parts) -> std::string {
  std::string out;
  for (const std::string_view part : parts) {
    out.append(part);
    out.push_back('\0');
  }
  return out;
}

auto resolve_target_principal(const cms::rpc::VerifiedCall& call, const std::string& requested)
    -> Result<std::string> {
  if (requested.empty()) {
    if (!is_valid_uuid_text(call.claims.sub)) {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied, "caller assertion subject must identify a principal"));
    }
    return call.claims.sub;
  }
  if (!is_valid_uuid_text(requested)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (requested != call.claims.sub &&
      !grpc_detail::claim_has_capability(call, "user:write")) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "caller may only act on its own principal without user:write"));
  }
  return requested;
}

struct OidcCallbackPhaseA {
  OidcStateRecord record;
  std::int64_t now_epoch{0};
  std::string digest;
};

}  // namespace

grpc::Status AuthGrpcService::RegisterPasskey(grpc::ServerContext* /*context*/,
                                              const cms::v1::RegisterPasskeyRequest* request,
                                              cms::v1::RegisterPasskeyResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto principal_id = resolve_target_principal(*call, request->principal_id());
  if (!principal_id) {
    return cms::rpc::to_grpc_status(principal_id.error());
  }
  const std::string digest =
      request_digest({request->principal_id(), request->challenge_id(),
                      request->attestation_json(), request->friendly_name()});
  // Burn phase: claim the idempotency key and burn the single-use challenge in a short committed
  // transaction, so a failed attestation still leaves exactly that challenge consumed.
  auto burned = run_tx<ChallengeRecord>([&](db::PgTransaction& tx) -> Result<ChallengeRecord> {
    auto claim = claim_idempotency(tx, call->caller_service, "RegisterPasskey",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    return consume_challenge(tx, request->challenge_id(), ChallengeKind::passkey_register);
  });
  if (!burned) {
    return cms::rpc::to_grpc_status(burned.error());
  }
  auto result = run_tx<std::string>([&](db::PgTransaction& tx) -> Result<std::string> {
    auto claim = claim_idempotency(tx, call->caller_service, "RegisterPasskey",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto credential_id = finish_passkey_registration(
        tx, *principal_id, *burned, request->attestation_json(), request->friendly_name(),
        config_.flow);
    if (!credential_id) {
      return std::unexpected(credential_id.error());
    }
    response->set_credential_id(*credential_id);
    if (auto rec = finish_idempotency(tx, *claim, *credential_id); !rec) {
      return std::unexpected(rec.error());
    }
    return *credential_id;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::BeginPasskeyRegistration(
    grpc::ServerContext* /*context*/, const cms::v1::BeginPasskeyRegistrationRequest* request,
    cms::v1::BeginPasskeyRegistrationResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto principal_id = resolve_target_principal(*call, request->principal_id());
    if (!principal_id) {
      return std::unexpected(principal_id.error());
    }
    auto started = begin_passkey_registration(tx, *principal_id, config_.flow);
    if (!started) {
      return std::unexpected(started.error());
    }
    response->set_challenge_id(started->challenge_id);
    response->set_public_key_options_json(started->public_key_options_json);
    return true;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::VerifyPasskeyAssertion(
    grpc::ServerContext* /*context*/, const cms::v1::VerifyPasskeyAssertionRequest* request,
    cms::v1::VerifyPasskeyAssertionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string account_token =
      request->email().empty() ? "chal:" + request->challenge_id()
                               : "acct:" + detail::normalized_email_hash(request->email());
  const std::string source = request->client_ip().empty() ? "unknown" : request->client_ip();
  const std::string hard_key = "passkey:hard:" + account_token + ":" + source;
  const std::string soft_key = "passkey:soft:" + account_token;
  const std::string source_key = "passkey:src:" + source;
  if (auto allowed = check_rate_limit(hard_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_account_throttle(soft_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_source_rate_limit(source_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const std::string digest = request_digest({request->challenge_id(), request->assertion_json(),
                                             request->user_agent(), request->client_ip()});
  auto burned = run_tx<ChallengeRecord>([&](db::PgTransaction& tx) -> Result<ChallengeRecord> {
    auto claim = claim_idempotency(tx, call->caller_service, "VerifyPasskeyAssertion",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    return consume_challenge(tx, request->challenge_id(), ChallengeKind::passkey_assertion);
  });
  if (!burned) {
    if (burned.error().code == ErrorCode::permission_denied) {
      record_rate_failure(hard_key);
      record_account_throttle_failure(soft_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(burned.error());
  }
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "VerifyPasskeyAssertion",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto session = finish_passkey_assertion(tx, *burned, request->assertion_json(),
                                            request->user_agent(),
                                            optional_ip(request->client_ip()), config_.flow,
                                            config_.session);
    if (!session) {
      return std::unexpected(session.error());
    }
    response->set_opaque_session_token(session->opaque_session_token);
    response->set_csrf_token(session->csrf_token);
    if (auto filled = grpc_detail::fill_session_context(tx, session->session,
                                                        response->mutable_session(), true,
                                                        session->csrf_token);
        !filled) {
      return std::unexpected(filled.error());
    }
    if (auto rec = finish_idempotency(tx, *claim, "session:" + session->session.session_id);
        !rec) {
      return std::unexpected(rec.error());
    }
    return true;
  });
  if (!result) {
    if (result.error().code == ErrorCode::permission_denied) {
      record_rate_failure(hard_key);
      record_account_throttle_failure(soft_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(result.error());
  }
  record_rate_success(hard_key);
  record_account_throttle_success(soft_key);
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::BeginPasskeyAssertion(
    grpc::ServerContext* /*context*/, const cms::v1::BeginPasskeyAssertionRequest* request,
    cms::v1::BeginPasskeyAssertionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto started = begin_passkey_assertion(tx, request->email(), config_.flow);
    if (!started) {
      return std::unexpected(started.error());
    }
    response->set_challenge_id(started->challenge_id);
    response->set_public_key_options_json(started->public_key_options_json);
    return true;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::VerifyTotpOrRecovery(
    grpc::ServerContext* /*context*/, const cms::v1::VerifyTotpOrRecoveryRequest* request,
    cms::v1::VerifyTotpOrRecoveryResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string source_ip = challenge_client_ip(request->challenge_id());
  const std::string hard_key = "totp:chal:" + request->challenge_id();
  const std::string source_key =
      "totp:src:" + (source_ip.empty() ? "chal:" + request->challenge_id() : source_ip);
  if (auto allowed = check_rate_limit(hard_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_source_rate_limit(source_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const std::string digest = request_digest(
      {request->challenge_id(), request->code(), request->is_recovery_code() ? "1" : "0"});
  auto burned = run_tx<ChallengeRecord>([&](db::PgTransaction& tx) -> Result<ChallengeRecord> {
    auto claim = claim_idempotency(tx, call->caller_service, "VerifyTotpOrRecovery",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    return consume_challenge(tx, request->challenge_id(), ChallengeKind::totp_login);
  });
  if (!burned) {
    if (burned.error().code == ErrorCode::permission_denied) {
      record_rate_failure(hard_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(burned.error());
  }
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "VerifyTotpOrRecovery",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto session = verify_totp_login(tx, config_.sealer, *burned, request->code(),
                                     request->is_recovery_code(), &totp_guard_, "", std::nullopt,
                                     config_.session);
    if (!session) {
      return std::unexpected(session.error());
    }
    response->set_opaque_session_token(session->opaque_session_token);
    response->set_csrf_token(session->csrf_token);
    if (auto filled = grpc_detail::fill_session_context(tx, session->session,
                                                        response->mutable_session(), true,
                                                        session->csrf_token);
        !filled) {
      return std::unexpected(filled.error());
    }
    if (auto rec = finish_idempotency(tx, *claim, "session:" + session->session.session_id);
        !rec) {
      return std::unexpected(rec.error());
    }
    return true;
  });
  if (!result) {
    if (result.error().code == ErrorCode::permission_denied) {
      record_rate_failure(hard_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(result.error());
  }
  record_rate_success(hard_key);
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::BeginOidcAuthorize(
    grpc::ServerContext* /*context*/, const cms::v1::BeginOidcAuthorizeRequest* request,
    cms::v1::BeginOidcAuthorizeResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto started = begin_oidc_authorize(tx, config_.flow, request->provider_id(),
                                        request->redirect_uri(), request->return_to(),
                                        optional_ip(request->client_ip()));
    if (!started) {
      return std::unexpected(started.error());
    }
    response->set_authorization_url(started->authorization_url);
    response->set_state(started->state);
    grpc_detail::set_timestamp(response->mutable_expires_at(), started->expires_at_epoch);
    return true;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ListOidcProviders(
    grpc::ServerContext* /*context*/, const cms::v1::ListOidcProvidersRequest* /*request*/,
    cms::v1::ListOidcProvidersResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  for (const auto& provider : config_.flow.oidc_providers) {
    auto* entry = response->add_providers();
    entry->set_provider_id(provider.provider_id);
    entry->set_label(provider.label);
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ExchangeOidcCallback(
    grpc::ServerContext* /*context*/, const cms::v1::ExchangeOidcCallbackRequest* request,
    cms::v1::ExchangeOidcCallbackResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (request->authorization_code().empty()) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "OIDC authorization_code is empty"));
  }
  const std::string digest =
      request_digest({request->provider_id(), request->authorization_code(), request->state(),
                      request->nonce(), request->pkce_verifier(), request->user_agent(),
                      request->client_ip()});
  // Phase 1: short transaction consumes the single-use state; the identity provider HTTP call
  // happens only after this transaction commits, so a slow provider cannot time out the tx.
  auto phase_a = run_tx<OidcCallbackPhaseA>([&](db::PgTransaction& tx)
                                                -> Result<OidcCallbackPhaseA> {
    auto claim = claim_idempotency(tx, call->caller_service, "ExchangeOidcCallback",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto record = consume_oidc_callback_state(tx, config_.flow, request->provider_id(),
                                              request->state(), request->nonce(),
                                              request->pkce_verifier());
    if (!record) {
      return std::unexpected(record.error());
    }
    auto now = db_now_epoch(tx);
    if (!now) {
      return std::unexpected(now.error());
    }
    return OidcCallbackPhaseA{*record, *now, digest};
  });
  if (!phase_a) {
    return cms::rpc::to_grpc_status(phase_a.error());
  }
  // Phase 2: exchange code and verify the ID token with no database transaction open.
  auto claims = exchange_oidc_callback_token(config_.flow, *oidc_http_, oidc_verifier_,
                                             phase_a->record, request->authorization_code(),
                                             phase_a->now_epoch);
  if (!claims) {
    // State stays consumed: the callback must be restarted from BeginOidcAuthorize.
    return cms::rpc::to_grpc_status(claims.error());
  }
  // Phase 3: link or provision the verified identity and issue the browser session.
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "ExchangeOidcCallback",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto completed = complete_oidc_callback(
        tx, config_.flow, request->state(), phase_a->record, *claims, request->user_agent(),
        optional_ip(request->client_ip()), config_.session);
    if (!completed) {
      return std::unexpected(completed.error());
    }
    response->set_opaque_session_token(completed->session.opaque_session_token);
    response->set_csrf_token(completed->session.csrf_token);
    response->set_newly_provisioned(completed->newly_provisioned);
    if (auto filled = grpc_detail::fill_session_context(tx, completed->session.session,
                                                        response->mutable_session(), true,
                                                        completed->session.csrf_token);
        !filled) {
      return std::unexpected(filled.error());
    }
    if (auto rec = finish_idempotency(tx, *claim,
                                      "session:" + completed->session.session.session_id);
        !rec) {
      return std::unexpected(rec.error());
    }
    return true;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

}  // namespace cms::auth
