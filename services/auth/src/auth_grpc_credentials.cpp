#include <cms/auth/auth_grpc_service.hpp>

#include <algorithm>
#include <array>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <cms/auth/idempotency.hpp>
#include <cms/auth/password_mfa.hpp>
#include <cms/auth/uuid.hpp>
#include <cms/authz/policy.hpp>
#include <cms/rpc/status.hpp>

#include "flow_util.hpp"
#include "grpc_conv.hpp"

namespace cms::auth {
namespace {

auto request_digest(std::initializer_list<std::string_view> parts) -> std::string {
  std::string out;
  for (const std::string_view part : parts) {
    out.append(part);
    out.push_back('\0');
  }
  return out;
}

auto parse_caller_kind(const cms::rpc::VerifiedCall& call) -> authz::ActorKind {
  auto kind = authz::parse_actor_kind(call.claims.actor_kind);
  return kind ? *kind : authz::ActorKind::unspecified;
}

auto proto_credential_kind(cms::v1::CredentialKind kind) -> Result<ApiCredentialKind> {
  switch (kind) {
    case cms::v1::CREDENTIAL_KIND_UNSPECIFIED:
      return ApiCredentialKind::unspecified;
    case cms::v1::CREDENTIAL_KIND_PAT:
      return ApiCredentialKind::pat;
    case cms::v1::CREDENTIAL_KIND_OAUTH_JWT:
      return ApiCredentialKind::oauth_jwt;
    default:
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "unknown CredentialKind on the wire"));
  }
}

auto join_scopes(const google::protobuf::RepeatedField<int>& scopes) -> std::string {
  std::string out;
  for (const int value : scopes) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(std::to_string(value));
  }
  return out;
}

auto join_scope_names(const google::protobuf::RepeatedPtrField<std::string>& scopes) -> std::string {
  std::string out;
  for (const auto& value : scopes) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(value);
  }
  return out;
}

struct RoleGrant {
  std::string kind;
  std::vector<std::string> capabilities;
};

auto role_grant(cms::v1::AccountRole role, const AuthFlowConfig& flow) -> Result<RoleGrant> {
  if (role == cms::v1::ACCOUNT_ROLE_LEARNER) {
    return RoleGrant{"learner", flow.default_learner_caps};
  }
  if (role == cms::v1::ACCOUNT_ROLE_TEACHER) {
    return RoleGrant{"service",
                     {"content:read", "content:write", "content:publish", "submission:read",
                      "submission:grade", "user:read", "generation:write", "classroom:read",
                      "classroom:manage", "similarity:review"}};
  }
  if (role == cms::v1::ACCOUNT_ROLE_ADMIN) {
    std::vector<std::string> all;
    for (const auto& entry : authz::CAPABILITY_TABLE) {
      all.emplace_back(entry.name);
    }
    return RoleGrant{"admin", std::move(all)};
  }
  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "account role must be learner, teacher or admin"));
}

}  // namespace

grpc::Status AuthGrpcService::CreatePersonalAccessToken(
    grpc::ServerContext* /*context*/, const cms::v1::CreatePersonalAccessTokenRequest* request,
    cms::v1::CreatePersonalAccessTokenResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto scopes = grpc_detail::cap_names_from_proto(request->scopes());
  if (!scopes) {
    return cms::rpc::to_grpc_status(scopes.error());
  }
  if (!is_valid_uuid_text(call->claims.sub)) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied, "caller assertion subject must identify a principal"));
  }
  const std::int64_t expires_at = request->has_expires_at() ? request->expires_at().seconds() : 0;
  const std::string digest = request_digest(
      {request->label(), join_scopes(request->scopes()), std::to_string(expires_at)});
  auto result = run_tx<IssuedPat>([&](db::PgTransaction& tx) -> Result<IssuedPat> {
    auto claim = claim_idempotency(tx, call->caller_service, "CreatePersonalAccessToken",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto issued = create_pat_for_caller(tx, call->claims.sub, request->label(), *scopes,
                                        expires_at);
    if (!issued) {
      return std::unexpected(issued.error());
    }
    response->set_token_id(issued->token_id);
    response->set_plaintext_token(issued->plaintext_token);
    response->set_token_prefix(issued->token_prefix);
    grpc_detail::set_timestamp(response->mutable_expires_at(), issued->expires_at_epoch);
    if (auto rec = finish_idempotency(tx, *claim, issued->token_id); !rec) {
      return std::unexpected(rec.error());
    }
    return *issued;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::RevokePersonalAccessToken(
    grpc::ServerContext* /*context*/, const cms::v1::RevokePersonalAccessTokenRequest* request,
    cms::v1::RevokePersonalAccessTokenResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  std::optional<std::string> filter;
  if (!grpc_detail::claim_has_capability(*call, "user:write")) {
    if (!is_valid_uuid_text(call->claims.sub)) {
      return cms::rpc::to_grpc_status(Error::make(
          ErrorCode::permission_denied, "caller assertion subject must identify a principal"));
    }
    filter = call->claims.sub;
  }
  const std::string digest = request_digest({request->token_id()});
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "RevokePersonalAccessToken",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      const bool revoked = claim->resource_id == "1";
      response->set_revoked(revoked);
      return revoked;
    }
    std::optional<std::string_view> filter_view;
    if (filter) {
      filter_view = *filter;
    }
    auto revoked = revoke_pat(tx, request->token_id(), filter_view);
    if (!revoked) {
      return std::unexpected(revoked.error());
    }
    response->set_revoked(*revoked);
    if (auto rec = finish_idempotency(tx, *claim, *revoked ? "1" : "0"); !rec) {
      return std::unexpected(rec.error());
    }
    return *revoked;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::IntrospectApiCredential(
    grpc::ServerContext* /*context*/, const cms::v1::IntrospectApiCredentialRequest* request,
    cms::v1::IntrospectApiCredentialResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto kind = proto_credential_kind(request->expected_kind());
  if (!kind) {
    return cms::rpc::to_grpc_status(kind.error());
  }
  auto result = run_tx<ApiIntrospectionOutcome>([&](db::PgTransaction& tx)
                                                    -> Result<ApiIntrospectionOutcome> {
    auto outcome = introspect_api_credential(tx, config_.sealer, request->bearer_token(), *kind,
                                             config_.flow);
    if (!outcome) {
      return std::unexpected(outcome.error());
    }
    response->set_active(outcome->active);
    if (outcome->active) {
      response->set_token_id(outcome->token_id);
      response->set_display_name(outcome->display_name);
      response->set_preferred_locale(grpc_detail::locale_from_text(outcome->preferred_locale));
      grpc_detail::set_timestamp(response->mutable_expires_at(), outcome->expires_at_epoch);
      grpc_detail::fill_actor(response->mutable_actor(), outcome->principal_id,
                              outcome->actor_kind, outcome->effective_caps);
      grpc_detail::fill_caps(outcome->effective_caps, response->mutable_scopes());
      if (!request->target_service().empty()) {
        MintServiceAssertionInput input;
        input.caller_peer_san = call->peer_san;
        input.target_service = request->target_service();
        input.issuer = config_.flow.assertion_issuer;
        input.subject_id = outcome->principal_id;
        input.actor_kind = outcome->actor_kind;
        input.caps = outcome->effective_caps;
        input.ttl_seconds = static_cast<std::int32_t>(DEFAULT_ASSERTION_TTL_SECONDS);
        input.step_up_exp = 0;
        input.auth_method = "credential:" + outcome->token_id;
        auto minted = mint_service_assertion_from_db(tx, config_.sealer, input);
        if (!minted) {
          return std::unexpected(minted.error());
        }
        response->set_paseto_assertion(minted->paseto_assertion);
      }
    }
    return *outcome;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ExchangeOAuthToken(
    grpc::ServerContext* /*context*/, const cms::v1::ExchangeOAuthTokenRequest* request,
    cms::v1::ExchangeOAuthTokenResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  const std::string digest =
      request_digest({request->grant_type(), request->client_id(), request->code(),
                      request->redirect_uri(), request->code_verifier(), request->refresh_token(),
                      join_scope_names(request->scopes())});
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "ExchangeOAuthToken",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      return std::unexpected(Error::make(
          ErrorCode::conflict, "idempotency key already used for a non-replayable RPC"));
    }
    auto exchanged = exchange_oauth_credential(
        tx, config_.sealer, request->grant_type(), request->client_id(), request->code(),
        request->redirect_uri(), request->code_verifier(), request->refresh_token(), config_.flow);
    if (!exchanged) {
      return std::unexpected(exchanged.error());
    }
    if (!exchanged->ok) {
      return std::unexpected(Error::make(
          ErrorCode::permission_denied,
          exchanged->failure_reason.empty() ? "OAuth token exchange failed"
                                            : exchanged->failure_reason));
    }
    response->set_access_token(exchanged->access_token);
    response->set_refresh_token(exchanged->refresh_token);
    response->set_token_type(exchanged->token_type);
    response->set_expires_in_seconds(exchanged->expires_in_seconds);
    response->set_scope(exchanged->scope);
    if (auto rec = finish_idempotency(tx, *claim, "exchanged"); !rec) {
      return std::unexpected(rec.error());
    }
    return true;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::GetJwks(grpc::ServerContext* /*context*/,
                                      const cms::v1::GetJwksRequest* /*request*/,
                                      cms::v1::GetJwksResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto result = run_tx<JwksDocument>([&](db::PgTransaction& tx) -> Result<JwksDocument> {
    auto key = ensure_signing_key(tx, config_.sealer, config_.flow.signing_kid);
    if (!key) {
      return std::unexpected(key.error());
    }
    auto jwks = export_jwks(tx);
    if (!jwks) {
      return std::unexpected(jwks.error());
    }
    response->set_jwks_json(jwks->jwks_json);
    response->set_active_kid(jwks->active_kid);
    return *jwks;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::MintServiceAssertion(
    grpc::ServerContext* /*context*/, const cms::v1::MintServiceAssertionRequest* request,
    cms::v1::MintServiceAssertionResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  auto caps = grpc_detail::caps_from_proto(request->subject().capabilities());
  if (!caps) {
    return cms::rpc::to_grpc_status(caps.error());
  }
  const auto subject_kind = grpc_detail::actor_kind_from_proto(request->subject().kind());
  auto result = run_tx<MintedAssertion>([&](db::PgTransaction& tx) -> Result<MintedAssertion> {
    auto minted = mint_assertion_for_caller(
        tx, config_.sealer, config_.flow, call->peer_san, request->target_service(),
        request->subject().id(), subject_kind, *caps, request->ttl_seconds(),
        request->session_id(), request->credential_id());
    if (!minted) {
      return std::unexpected(minted.error());
    }
    response->set_paseto_assertion(minted->paseto_assertion);
    grpc_detail::set_timestamp(response->mutable_expires_at(), minted->expires_at_epoch);
    return *minted;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ResolvePrincipal(
    grpc::ServerContext* /*context*/, const cms::v1::ResolvePrincipalRequest* request,
    cms::v1::ResolvePrincipalResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!is_valid_uuid_text(request->principal_id())) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  if (request->principal_id() != call->claims.sub &&
      !grpc_detail::claim_has_capability(*call, "user:read")) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied, "caller may only resolve itself without user:read"));
  }
  auto result = run_tx<ResolvedPrincipal>([&](db::PgTransaction& tx) -> Result<ResolvedPrincipal> {
    auto principal = resolve_principal(tx, request->principal_id());
    if (!principal) {
      return std::unexpected(principal.error());
    }
    grpc_detail::fill_actor(response->mutable_actor(), principal->principal_id, principal->kind,
                            principal->capabilities);
    response->set_display_name(principal->display_name);
    response->set_email(principal->email);
    response->set_status(grpc_detail::status_from_text(principal->status));
    response->set_preferred_locale(grpc_detail::locale_from_text(principal->preferred_locale));
    return *principal;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::ListAccounts(grpc::ServerContext* /*context*/,
                                           const cms::v1::ListAccountsRequest* request,
                                           cms::v1::ListAccountsResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (call->assertion_verified && !grpc_detail::claim_has_capability(*call, "user:read")) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::permission_denied, "user:read capability is required"));
  }
  if (!call->assertion_verified && call->peer_san != config_.runtime.mtls_identity) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::permission_denied, "account listing requires an operator identity"));
  }
  AccountQuery query;
  query.page_size = request->page().page_size();
  query.page_token = request->page().page_token();
  query.search = request->search();
  query.status_filter = grpc_detail::text_from_status_filter(request->status_filter());
  query.role_filter = grpc_detail::text_from_role_filter(request->role_filter());
  auto result = run_tx<AccountPage>([&](db::PgTransaction& tx) -> Result<AccountPage> {
    auto page = list_accounts(tx, config_.flow, query);
    if (!page) {
      return std::unexpected(page.error());
    }
    for (const auto& row : page->accounts) {
      auto* item = response->add_accounts();
      item->set_principal_id(row.principal_id);
      item->set_email(row.email);
      item->set_display_name(row.display_name);
      item->set_role(grpc_detail::role_from_text(row.role));
      item->set_status(grpc_detail::status_from_text(row.status));
      item->set_organization_id(row.organization_id);
      item->set_organization_name(row.organization_name);
      item->set_is_external(row.is_external);
      grpc_detail::set_timestamp(item->mutable_created_at(), row.created_at_epoch);
    }
    response->mutable_page_info()->set_next_page_token(page->next_page_token);
    response->mutable_page_info()->set_has_more(page->has_more);
    response->set_total(page->total);
    return *page;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::CreateAccount(grpc::ServerContext* /*context*/,
                                            const cms::v1::CreateAccountRequest* request,
                                            cms::v1::CreateAccountResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!call->assertion_verified && call->peer_san != config_.runtime.mtls_identity) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::permission_denied, "account creation requires an operator identity"));
  }
  auto grant = role_grant(request->role(), config_.flow);
  if (!grant) {
    return cms::rpc::to_grpc_status(grant.error());
  }
  auto password_hash = hash_password(request->password());
  if (!password_hash) {
    return cms::rpc::to_grpc_status(password_hash.error());
  }
  auto result = run_tx<std::string>([&](db::PgTransaction& tx) -> Result<std::string> {
    return create_account(tx, request->email(), request->username(), grant->kind, *password_hash,
                          grant->capabilities);
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  response->set_principal_id(*result);
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::GetAccountStats(grpc::ServerContext* /*context*/,
                                              const cms::v1::GetAccountStatsRequest* /*request*/,
                                              cms::v1::GetAccountStatsResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!grpc_detail::claim_has_capability(*call, "user:read")) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::permission_denied, "user:read capability is required"));
  }
  auto result = run_tx<AccountStats>([&](db::PgTransaction& tx) -> Result<AccountStats> {
    auto stats = get_account_stats(tx);
    if (!stats) {
      return std::unexpected(stats.error());
    }
    response->set_pending_count(stats->pending);
    response->set_active_count(stats->active);
    response->set_suspended_count(stats->suspended);
    response->set_closed_count(stats->closed);
    response->set_total_count(stats->total);
    return *stats;
  });
  if (!result) {
    return cms::rpc::to_grpc_status(result.error());
  }
  return grpc::Status::OK;
}

grpc::Status AuthGrpcService::CloseAccount(grpc::ServerContext* /*context*/,
                                           const cms::v1::CloseAccountRequest* request,
                                           cms::v1::CloseAccountResponse* response) {
  auto call = cms::rpc::require_current_call();
  if (!call) {
    return cms::rpc::to_grpc_status(call.error());
  }
  if (!is_valid_uuid_text(request->principal_id())) {
    return cms::rpc::to_grpc_status(
        Error::make(ErrorCode::invalid_argument, "invalid principal_id UUID"));
  }
  const bool is_self = call->claims.sub == request->principal_id();
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  const bool live_step_up = cms::crypto::has_valid_step_up(call->claims, now) &&
                            !call->claims.auth_method.empty();
  if (!is_self && (!grpc_detail::claim_has_capability(*call, "user:write") || !live_step_up)) {
    return cms::rpc::to_grpc_status(Error::make(
        ErrorCode::permission_denied,
        "closing another account requires user:write and live step_up_exp"));
  }
  const std::string digest = request_digest({request->principal_id(), request->reason()});
  auto result = run_tx<bool>([&](db::PgTransaction& tx) -> Result<bool> {
    auto claim = claim_idempotency(tx, call->caller_service, "CloseAccount",
                                   request->idempotency_key(), digest);
    if (!claim) {
      return std::unexpected(claim.error());
    }
    if (claim->replay) {
      auto closed_at = detail::parse_int64_text(claim->resource_id);
      if (!closed_at) {
        return std::unexpected(Error::make(ErrorCode::internal, "corrupt idempotency replay"));
      }
      response->set_closed(true);
      grpc_detail::set_timestamp(response->mutable_closed_at(), *closed_at);
      return true;
    }
    std::string reason = detail::trim_copy(request->reason());
    if (reason.empty()) {
      reason = "user_requested_erasure";
    }
    if (reason.size() > 512) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "close reason exceeds 512 bytes"));
    }
    const CloseAccountInput input{request->principal_id(), call->claims.sub,
                                  parse_caller_kind(*call), reason, call->request_id,
                                  call->traceparent};
    auto closed = close_account(tx, input);
    if (!closed) {
      return std::unexpected(closed.error());
    }
    response->set_closed(true);
    grpc_detail::set_timestamp(response->mutable_closed_at(), closed->closed_at_epoch);
    if (auto rec = finish_idempotency(tx, *claim, std::to_string(closed->closed_at_epoch)); !rec) {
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
