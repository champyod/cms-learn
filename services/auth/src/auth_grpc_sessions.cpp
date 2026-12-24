#include <cms/auth/auth_grpc_service.hpp>

#include <array>
#include <initializer_list>
#include <optional>
#include <string>

#include <cms/auth/challenge_store.hpp>
#include <cms/auth/idempotency.hpp>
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

auto load_session_principal(db::PgTransaction& tx, std::string_view session_id)
    -> Result<std::string> {
  if (!is_valid_uuid_text(session_id)) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "invalid session_id UUID"));
  }
  constexpr std::string_view sql =
      "SELECT s.principal_id::text"
      " FROM browser_sessions s JOIN principals p ON p.id = s.principal_id"
      " WHERE s.id = $1::uuid AND s.revoked_at IS NULL AND s.rotated_at IS NULL"
      "   AND s.expires_at > now() AND p.status = 'active'";
  const std::array<db::PgParam, 1> params{db::PgParam::text(session_id)};
  auto res = tx.exec_params(sql, params);
  if (!res) {
    return std::unexpected(res.error());
  }
  if (res->row_count() != 1) {
    return std::unexpected(
        Error::make(ErrorCode::permission_denied, "active unrotated session not found"));
  }
  return std::string(res->text(0, 0));
}

struct CreateOutcome {
  bool authenticated{false};
};

struct RotateOutcome {
  bool theft_detected{false};
};

}  // namespace

AuthGrpcService::AuthGrpcService(AuthServiceConfig& config, std::shared_ptr<db::PgPool> pool,
                                 std::unique_ptr<OidcHttpClient> oidc_http)
    : config_(config),
      pool_(std::move(pool)),
      oidc_http_(oidc_http ? std::move(oidc_http) : create_oidc_http_client()),
      oidc_verifier_(oidc_http_.get()) {}

auto AuthGrpcService::check_rate_limit(std::string_view key) -> Result<void> {
  const auto decision = limiter_.check(key);
  if (!decision.allowed) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "rate limited; retry after " + std::to_string(decision.retry_after_seconds) + " seconds"));
  }
  return {};
}

void AuthGrpcService::record_rate_failure(std::string_view key) { (void)limiter_.record_failure(key); }

void AuthGrpcService::record_rate_success(std::string_view key) { limiter_.record_success(key); }

auto AuthGrpcService::check_account_throttle(std::string_view account_key) -> Result<void> {
  const auto decision = account_soft_limiter_.check(account_key);
  if (!decision.allowed) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "account temporarily throttled; retry after " +
            std::to_string(decision.retry_after_seconds) + " seconds"));
  }
  return {};
}

void AuthGrpcService::record_account_throttle_failure(std::string_view account_key) {
  (void)account_soft_limiter_.record_failure(account_key);
}

void AuthGrpcService::record_account_throttle_success(std::string_view account_key) {
  account_soft_limiter_.record_success(account_key);
}

auto AuthGrpcService::challenge_client_ip(std::string_view challenge_id) -> std::string {
  if (!is_valid_uuid_text(challenge_id)) {
    return {};
  }
  auto conn = pool_->acquire();
  if (!conn) {
    return {};
  }
  constexpr std::string_view sql =
      "SELECT COALESCE(client_ip::text, '') FROM auth_challenges WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> params{db::PgParam::text(challenge_id)};
  auto res = conn->exec_params(sql, params);
  if (!res || res->row_count() != 1) {
    return {};
  }
  return std::string(res->text(0, 0));
}

auto AuthGrpcService::session_client_ip(std::string_view session_id) -> std::string {
  if (!is_valid_uuid_text(session_id)) {
    return {};
  }
  auto conn = pool_->acquire();
  if (!conn) {
    return {};
  }
  constexpr std::string_view sql =
      "SELECT COALESCE(client_ip::text, '') FROM browser_sessions WHERE id = $1::uuid";
  const std::array<db::PgParam, 1> params{db::PgParam::text(session_id)};
  auto res = conn->exec_params(sql, params);
  if (!res || res->row_count() != 1) {
    return {};
  }
  return std::string(res->text(0, 0));
}

auto AuthGrpcService::check_source_rate_limit(std::string_view key) -> Result<void> {
  const auto decision = source_limiter_.check(key);
  if (!decision.allowed) {
    return std::unexpected(Error::make(
        ErrorCode::permission_denied,
        "source rate limited; retry after " + std::to_string(decision.retry_after_seconds) +
            " seconds"));
  }
  return {};
}

void AuthGrpcService::record_source_rate_failure(std::string_view key) {
  (void)source_limiter_.record_failure(key);
}

grpc::Status AuthGrpcService::VerifyBrowserSession(
    grpc::ServerContext* /*context*/, const cms::v1::VerifyBrowserSessionRequest* request,
    cms::v1::VerifyBrowserSessionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto result = run_tx<SessionContext>([&](db::PgTransaction& tx) -> Result<SessionContext> {
    CsrfCheckInput csrf{request->is_state_changing(),
                        request->sec_fetch_site(),
                        request->origin(),
                        config_.flow.webauthn_origin,
                        request->csrf_token(),
                        {}};
    auto verified = verify_session(tx, request->opaque_session_token(), csrf, config_.session,
                                   call->request_id, call->traceparent);
    if (!verified) {
      return std::unexpected(verified.error());
    }
    response->set_valid(verified->valid);
    if (!verified->valid) {
      response->set_failure_reason(verified->failure_reason);
      if (verified->theft_detected) {
        response->mutable_session()->set_session_id(verified->session.session_id);
        response->mutable_session()->set_family_id(verified->session.family_id);
        response->mutable_session()->set_theft_detected(true);
      }
      return SessionContext{};
    }
    if (auto filled = grpc_detail::fill_session_context(tx, verified->session,
                                                        response->mutable_session(), false, "");
        !filled) {
      return std::unexpected(filled.error());
    }
    response->set_display_name(response->session().display_name());
    response->set_preferred_locale(response->session().preferred_locale());
    return verified->session;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::CreateBrowserSession(
    grpc::ServerContext* /*context*/, const cms::v1::CreateBrowserSessionRequest* request,
    cms::v1::CreateBrowserSessionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string account_hash = detail::normalized_email_hash(request->email());
  const std::string source = request->client_ip().empty() ? "unknown" : request->client_ip();
  const std::string hard_key = "login:hard:" + account_hash + ":" + source;
  const std::string soft_key = "login:soft:" + account_hash;
  const std::string source_key = "login:src:" + source;
  if (auto allowed = check_rate_limit(hard_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_account_throttle(soft_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_source_rate_limit(source_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  const std::string digest = request_digest(
      {request->email(), request->password(), request->user_agent(), request->client_ip()});
  auto result = run_tx<CreateOutcome>([&](db::PgTransaction& tx) -> Result<CreateOutcome> {
    auto claim = claim_idempotency(tx, call->caller_service, "CreateBrowserSession",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto outcome = password_login(tx, request->email(), request->password(), request->user_agent(),
                                  optional_ip(request->client_ip()), config_.session);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    if (outcome->requires_totp) {
      response->set_requires_totp(true);
      response->set_challenge_id(outcome->challenge_id);
      if (auto rec = finish_idempotency(tx, *claim, "totp:" + outcome->challenge_id); !rec) {
        return std::unexpected(rec.error());
      }
      return CreateOutcome{false};
    }
    response->set_opaque_session_token(outcome->session.opaque_session_token);
    response->set_csrf_token(outcome->session.csrf_token);
    if (auto filled = grpc_detail::fill_session_context(tx, outcome->session.session,
                                                        response->mutable_session(), true,
                                                        outcome->session.csrf_token);
        !filled) {
      return std::unexpected(filled.error());
    }
    if (auto rec = finish_idempotency(tx, *claim, "session:" + outcome->session.session.session_id);
        !rec) {
      return std::unexpected(rec.error());
    }
    return CreateOutcome{true};
  });
  if (!result) {
    if (result.error().code == ErrorCode::permission_denied) {
      record_rate_failure(hard_key);
      record_account_throttle_failure(soft_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(result.error());
  }
  if (result->authenticated) {
    record_rate_success(hard_key);
    record_account_throttle_success(soft_key);
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::RotateBrowserSession(
    grpc::ServerContext* /*context*/, const cms::v1::RotateBrowserSessionRequest* request,
    cms::v1::RotateBrowserSessionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string digest = request_digest(
      {request->opaque_session_token(), request->privilege_change() ? "1" : "0",
       request->user_agent(), request->client_ip()});
  auto result = run_tx<RotateOutcome>([&](db::PgTransaction& tx) -> Result<RotateOutcome> {
    auto claim = claim_idempotency(tx, call->caller_service, "RotateBrowserSession",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto rotated = rotate_session(tx, request->opaque_session_token(), request->privilege_change(),
                                  request->user_agent(), optional_ip(request->client_ip()),
                                  config_.session, call->request_id, call->traceparent);
    if (!rotated) {
      return std::unexpected(rotated.error());
    }
    if (rotated->theft_detected) {
      return RotateOutcome{true};
    }
    if (rotated->grace_window_hit) {
      response->set_grace_window_hit(true);
      if (auto filled = grpc_detail::fill_session_context(tx, rotated->session,
                                                          response->mutable_session(), false, "");
          !filled) {
        return std::unexpected(filled.error());
      }
      if (auto rec = finish_idempotency(tx, *claim, "grace:" + rotated->session.session_id); !rec) {
        return std::unexpected(rec.error());
      }
      return RotateOutcome{false};
    }
    response->set_opaque_session_token(rotated->opaque_session_token);
    response->set_csrf_token(rotated->csrf_token);
    if (auto filled = grpc_detail::fill_session_context(tx, rotated->session,
                                                        response->mutable_session(), true,
                                                        rotated->csrf_token);
        !filled) {
      return std::unexpected(filled.error());
    }
    if (auto rec = finish_idempotency(tx, *claim, "session:" + rotated->session.session_id); !rec) {
      return std::unexpected(rec.error());
    }
    return RotateOutcome{false};
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  if (result->theft_detected) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::permission_denied, "session reuse detected; family revoked"));
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::RevokeBrowserSession(
    grpc::ServerContext* /*context*/, const cms::v1::RevokeBrowserSessionRequest* request,
    cms::v1::RevokeBrowserSessionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!is_valid_uuid_text(request->session_id())) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "invalid session_id UUID"));
  }
  const std::string digest =
      request_digest({request->session_id(), request->revoke_entire_family() ? "1" : "0"});
  auto result = run_tx<std::int32_t>([&](db::PgTransaction& tx) -> Result<std::int32_t> {
    auto claim = claim_idempotency(tx, call->caller_service, "RevokeBrowserSession",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      auto revoked = detail::parse_int64_text(claim->resource_id);
      if (!revoked) {
        return std::unexpected(Error::make(ErrorCode::internal, "corrupt idempotency replay"));
      }
      response->set_revoked_count(static_cast<std::int32_t>(*revoked));
      return static_cast<std::int32_t>(*revoked);
    }
    constexpr std::string_view owner_sql =
        "SELECT principal_id::text FROM browser_sessions WHERE id = $1::uuid";
    const std::array<db::PgParam, 1> owner_params{db::PgParam::text(request->session_id())};
    auto owner = tx.exec_params(owner_sql, owner_params);
    if (!owner) {
      return std::unexpected(owner.error());
    }
    if (owner->row_count() == 1 && owner->text(0, 0) != call->claims.sub) {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied, "session belongs to another principal"));
    }
    auto revoked = revoke_session(tx, request->session_id(), request->revoke_entire_family(),
                                  "user_logout");
    if (!revoked) {
      return std::unexpected(revoked.error());
    }
    response->set_revoked_count(*revoked);
    if (auto rec = finish_idempotency(tx, *claim, std::to_string(*revoked)); !rec) {
      return std::unexpected(rec.error());
    }
    return *revoked;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ElevateStepUp(grpc::ServerContext* /*context*/,
                                            const cms::v1::ElevateStepUpRequest* request,
                                            cms::v1::ElevateStepUpResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string rate_key = "stepup:acct:" + request->session_id();
  const std::string source_ip = session_client_ip(request->session_id());
  const std::string source_key =
      "stepup:src:" + (source_ip.empty() ? "sess:" + request->session_id() : source_ip);
  if (auto allowed = check_rate_limit(rate_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  if (auto allowed = check_source_rate_limit(source_key); !allowed) {
    return cms::rpc::to_grpc_status(allowed.error());
  }
  std::string proof_value;
  switch (request->proof_case()) {
    case cms::v1::ElevateStepUpRequest::kTotpCode:
      proof_value = "totp:" + request->totp_code();
      break;
    case cms::v1::ElevateStepUpRequest::kRecoveryCode:
      proof_value = "recovery:" + request->recovery_code();
      break;
    case cms::v1::ElevateStepUpRequest::kWebauthnAssertionJson:
      proof_value = "webauthn:" + request->webauthn_assertion_json();
      break;
    default:
      proof_value = "none";
      break;
  }
  const std::string digest = request_digest({request->session_id(), proof_value});
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "ElevateStepUp",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto principal_id = load_session_principal(tx, request->session_id());
    if (!principal_id) {
      return std::unexpected(principal_id.error());
    }
    if (*principal_id != call->claims.sub) {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied, "session belongs to another principal"));
    }
    switch (request->proof_case()) {
      case cms::v1::ElevateStepUpRequest::kTotpCode: {
        auto now = db_now_epoch(tx);
        if (!now) {
          return std::unexpected(now.error());
        }
        auto step = verify_totp_factor(tx, config_.sealer, *principal_id, request->totp_code(),
                                       *now, std::nullopt, &totp_guard_);
        if (!step) {
          return std::unexpected(step.error());
        }
        break;
      }
      case cms::v1::ElevateStepUpRequest::kRecoveryCode: {
        auto consumed = consume_recovery_code(tx, *principal_id, request->recovery_code());
        if (!consumed) {
          return std::unexpected(consumed.error());
        }
        break;
      }
      case cms::v1::ElevateStepUpRequest::kWebauthnAssertionJson:
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "WebAuthn step-up requires a challenge-bound assertion flow not exposed here"));
      default:
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "step-up proof is required"));
    }
    auto elevated = elevate_step_up_rotated(tx, request->session_id(), DEFAULT_STEP_UP_TTL_SECONDS,
                                            "", std::nullopt);
    if (!elevated) {
      return std::unexpected(elevated.error());
    }
    response->set_rotated_session_token(elevated->rotated_session_token);
    response->set_rotated_csrf_token(elevated->rotated_csrf_token);
    if (elevated->session.step_up_expires_at_epoch) {
      grpc_detail::set_timestamp(response->mutable_step_up_expires_at(),
                                 *elevated->session.step_up_expires_at_epoch);
    }
    if (auto rec = finish_idempotency(tx, *claim, elevated->session.session_id); !rec) {
      return std::unexpected(rec.error());
    }
    return true;
  });
  if (!result) {
    if (result.error().code == ErrorCode::permission_denied) {
      record_rate_failure(rate_key);
      record_source_rate_failure(source_key);
    }
    return cms::rpc::to_grpc_status(result.error());
  }
  record_rate_success(rate_key);
  return grpc::Status::OK;
}

}  // namespace cms::auth
