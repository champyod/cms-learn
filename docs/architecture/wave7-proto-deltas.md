# Wave 7 Proto Contract Deltas and RPC Foundation

Status: accepted. This contract extends the Wave 0 proto contract for the live backend. Every
change below is additive or wire-compatible with Wave 0: existing field numbers, message names,
and RPC signatures keep their meaning.

## 1. Wire Contract Deltas

### 1.1 Common (`proto/cms/v1/common.proto`)

- Moved verbatim from `admin_uds.proto` (same package, names, and field numbers):
  `ServiceHealthEntry`, `GetServiceHealthRequest`, `GetServiceHealthResponse`.
- `admin_uds.proto` now imports `common.proto` directly and keeps using the same types.
- Compatibility: wire-compatible type move; only the defining file changed.

### 1.2 Auth (`proto/cms/v1/auth.proto`)

- `CreateBrowserSessionResponse`: `requires_totp = 4`, `challenge_id = 5`. When
  `requires_totp` is true no session is issued; `challenge_id` feeds
  `VerifyTotpOrRecovery` or `ElevateStepUp`.
- `SessionContext`: `csrf_token = 8`, `display_name = 9`, `preferred_locale = 10`.
- `VerifyBrowserSessionResponse`: `display_name = 5`, `preferred_locale = 6`.
- `IntrospectApiCredentialResponse`: `display_name = 7`, `preferred_locale = 8`.
- New RPCs:
  - `BeginPasskeyAssertion(BeginPasskeyAssertionRequest{email=1,user_agent=2,client_ip=3})`
    returns `{challenge_id=1, public_key_options_json=2}`.
  - `BeginPasskeyRegistration({principal_id=1,friendly_name=2})` returns
    `{challenge_id=1, public_key_options_json=2}`.
  - `BeginOidcAuthorize({provider_id=1,redirect_uri=2,return_to=3,client_ip=4,user_agent=5})`
    returns `{authorization_url=1, state=2, expires_at=3}`. The server stores nonce and
    PKCE verifier keyed by `state`.
  - `ListOidcProviders({})` returns `repeated OidcProvider{provider_id=1,label=2}`.
  - `ListAccounts({PageRequest page=1,string search=2,PrincipalStatus status_filter=3,AccountRole role_filter=4})`
    returns `{repeated AccountSummary accounts=1, PageInfo page_info=2, int64 total=3}`.
  - `GetAccountStats({})` returns
    `{pending_count=1, active_count=2, suspended_count=3, closed_count=4, total_count=5}`.
- `VerifyPasskeyAssertionRequest`: `challenge_id = 5`, `email = 6`.
- `RegisterPasskeyRequest`: `challenge_id = 5`.
- New enum `AccountRole { UNSPECIFIED=0, LEARNER=1, TEACHER=2, ADMIN=3 }`.
- New messages: `BeginPasskeyAssertion*`, `BeginPasskeyRegistration*`,
  `BeginOidcAuthorize*`, `ListOidcProviders*`, `ListAccounts*`, `AccountSummary`,
  `GetAccountStats*`.
- `ExchangeOidcCallbackRequest` keeps its fields; `nonce` and `pkce_verifier` may be empty
  because the server resolves them from the pending `state` row.
- Compatibility: all new fields use numbers above the previous maximum. The added enum and
  messages do not alter existing enumerators.

### 1.3 Bank (`proto/cms/v1/bank.proto`)

- New `ExampleCase { input=1, output=2 }`.
- `TaskSummary`: `slug = 11`, `rating = 12` (double), `is_solved = 13`,
  `difficulty_label = 14`.
- `TaskDetail`: `examples = 11`, `starter_source = 12`, `rating = 13` (double),
  `difficulty_label = 14`, `memory_limit_kb = 15`, `slug = 16`,
  `language_tokens = 17` (exact tokens: `c17`, `cpp11`..`cpp23`, `python3_cpython`, `python3_pypy`, `java_lts`, `rust`; legacy aliases like `cpp`/`python` map to the matching variant).
- `GetTaskRequest`: `task_slug = 3` (alternative lookup), `classroom_ids = 4`
  (request-scoped visibility hint).
- `ListTasksRequest`: `search = 9`, `classroom_ids = 10`, `principal_id = 11`.
- `ListTasksResponse`: `total = 3`.
- `RecommendNextTasksRequest`: `classroom_ids = 7`, `solved_task_ids = 8`.
- `UpsertDraftRevisionRequest`: `statement_en_markdown = 18`,
  `statement_th_markdown = 19`, `examples = 20`, `starter_source = 21`.
- Compatibility: additive only.

### 1.4 Classroom (`proto/cms/v1/classroom.proto`)

- New RPCs: `ListClassrooms`, `ListMembers`, `ListSimilarityRuns`,
  `GetSubmissionEligibility`.
- `GetClassroomResponse`: `role = 7`, `description = 8`, `content_locale = 9`.
- `CreateClassroomRequest`: `description = 6`, `content_locale = 7`.
- `UpsertMemberRequest`: `display_name = 5`, `is_external = 6`.
- `PostAnnouncementRequest`: `body_html = 6` (server sanitizes again; precedence over
  `body_markdown` when non-empty).
- `Announcement`: `author_display_name = 7`.
- `Assignment`: `task_slug = 11`, `status = 12`, `is_submitted = 13`,
  `score = 14` (double), `max_score = 15` (double), `created_at = 16`.
- `ListAssignmentsRequest`: `principal_id = 3`.
- `GradebookCell`: `max_score = 6`.
- `SimilarityPair`: `method = 10`.
- New messages: `ClassroomSummary`, `ListClassrooms*`, `MemberSummary`, `ListMembers*`,
  `SimilarityRunSummary`, `ListSimilarityRuns*`,
  `GetSubmissionEligibilityRequest{classroom_id=1,assignment_id=2,principal_id=3}`,
  `GetSubmissionEligibilityResponse{allowed=1,in_olympiad_window=2,late_policy=3,deadline_at=4,extra_time_seconds=5,extended_due_at=6,denial_code=7}`.
- `denial_code` values: `ok`, `not_open`, `timer_not_started`, `late_disallowed`,
  `assignment_mismatch`, `not_member`.
- Compatibility: additive only.

### 1.5 Submission (`proto/cms/v1/submission.proto`)

- Imports `cms/v1/judge.proto`.
- New server-streaming RPC:
  `StreamJudgeEvents(StreamJudgeEventsRequest{submission_id=1,run_id=2,after_event_seq=3})`
  returns `stream cms.v1.JudgeEvent`. Replays buffered events with `event_seq > after_event_seq`
  best effort, then streams live events.
- `CreateSubmissionResponse`: `job_id = 6`, `stream_topic = 7`.
- `SubmissionRun`: `job_id = 14`, `stream_topic = 15`.
- `SubmissionDetail`: `job_id = 12`, `stream_topic = 13`.
- `stream_topic` convention: `cms.judge.events.submission.<job_id>`. `job_id` equals
  `run_id` in the current implementation.
- Compatibility: additive only; `JudgeEvent` is reused unchanged.

### 1.6 Control (`proto/cms/v1/control.proto`)

- `ControlService` adds `GetServiceHealth(GetServiceHealthRequest) returns
  (GetServiceHealthResponse)` using the messages moved to `common.proto`.
- `RotateSealKeyRequest`: `reason = 3`.
- `ListAuditEntriesRequest`: `source_service = 6`, `AuditOutcome outcome = 7`.
- `ListAuditEntriesResponse`: `total = 3`.
- Compatibility: additive only.

### 1.7 Admin UDS (`proto/cms/v1/admin_uds.proto`)

- Imports `common.proto` for the moved health messages. RPC signatures unchanged.

## 2. East-West Trust Contract

- Raw certificate SAN is `cms-<service>` (for example `cms-gateway`, `cms-bank`).
  The server extracts the single SAN from the verified mTLS peer certificate
  (`auth_context()->GetPeerIdentity()`); multiple SANs, a missing SAN, or a SAN that is not
  `cms-<service>` fail closed with `PERMISSION_DENIED`.
- `peer_san` assertion claim equals the raw certificate SAN (`cms-gateway`).
- Assertion `aud` is the bare target service name (`auth`, `bank`, `classroom`,
  `submission`, `control`) and must match `RpcServerConfig.service_name`.
- Assertion issuer is `CMS_ASSERTION_ISSUER` (default `cms-auth`).
- Default allowed caller SANs: `cms-gateway`, `cms-control`, `cms-generator`,
  `cms-submission`, `cms-classroom`. The first three are the Wave 0 callers; `cms-submission`
  and `cms-classroom` were added so a submission can mint assertions for its outbound Bank and
  Classroom calls and so the submission server accepts `aud=submission` assertions from the
  Classroom service (for example eligibility lookups). The auth server additionally lists
  `cms-bank` in its allowed peer SANs so Bank can fetch the auth JWKS through `GetJwks`; `cms-bank`
  is not in the `MintServiceAssertion` allowlist, which stays at the same five callers. Any other
  SAN fails closed.
- `AssertionServerInterceptor` exempts only `/cms.v1.AuthService/GetJwks`,
  `/cms.v1.AuthService/MintServiceAssertion`, gRPC health (`/grpc.health.v1.Health/*`),
  and gRPC reflection (`/grpc.reflection.v1alpha.ServerReflection/*`,
  `/grpc.reflection.v1.ServerReflection/*`). Exempt calls still require a verified mTLS
  peer SAN and populate `peer_san`/`caller_service` in `VerifiedCall`.
- Non-exempt calls require non-duplicate `x-cms-assertion`, `x-request-id`, and
  `traceparent` metadata; a refused call is forced to `PERMISSION_DENIED` even if a
  handler produced another status.
- Unknown `kid` or unreachable JWKS fails closed.

## 3. Runtime Environment

Shared loader `cms::rpc::load_runtime_config()` reads:

| Variable | Default / rule |
|---|---|
| `CMS_SERVICE` | required lowercase service name |
| `CMS_GRPC_LISTEN_ADDR` | default `0.0.0.0:8443`; validated `host:port` or `[ipv6]:port` |
| `CMS_MTLS_CERT_FILE` | default `/var/lib/cms-learn/tls/tls.crt` |
| `CMS_MTLS_KEY_FILE` | default `/var/lib/cms-learn/tls/tls.key` |
| `CMS_MTLS_CA_FILE` | default `/var/lib/cms-learn/tls/ca.crt` |
| `CMS_MTLS_IDENTITY` | default `cms-<CMS_SERVICE>`; must equal `cms-<CMS_SERVICE>` |
| `DATABASE_URL` | required when requested by the service |
| `CMS_CONTROL_AUDIT_DATABASE_URL` | required when the audit writer pool is requested |
| `CMS_ASSERTION_ISSUER` | default `cms-auth` |
| `CMS_SEAL_MASTER_KEY_FILE` / `_ID` | optional; read by control/auth |
| `CMS_SEAL_MASTER_KEY_PREVIOUS_FILE` / `_ID` | optional dual-key rotation |
| `CMS_AUDIT_CHECKPOINT_SIGNING_KEY_FILE` / `_ID` | optional; read by control |
| `CMS_AUTH_ENDPOINT`, `CMS_BANK_ENDPOINT`, `CMS_CLASSROOM_ENDPOINT`, `CMS_SUBMISSION_ENDPOINT`, `CMS_CONTROL_ENDPOINT`, `CMS_GATEWAY_ENDPOINT` | endpoint per service, resolved by `cms::rpc::service_endpoint` |

Service-specific variables stay with their service (auth OIDC provider/WebAuthn settings,
control admin socket and UDS uid/gid allowlists, gateway public origin and static root).

## 4. CMake Targets and Generated Includes

- `cms::proto` (alias of static library `cms_proto`): runs `protoc` 3.21.12 plus
  `grpc_cpp_plugin` 1.51.1 over every `proto/cms/v1/*.proto` into the build tree.
  Generated code compiles with warnings disabled and includes exposed as `SYSTEM`.
  Link with `cms::proto`; include `<cms/v1/<name>.pb.h>` and
  `<cms/v1/<name>.grpc.pb.h>`; messages/stubs live in namespace `cms::v1`.
- `cms::rpc` (alias of static library `cms_rpc`): shared runtime config, mTLS credentials,
  assertion verify/mint/interceptors/JWKS cache, status mapping, server and channel
  bootstrap, health and reflection. Link with `cms::rpc`; includes are under
  `core/include/cms/rpc/`.
- `CMS_RPC_STANDALONE=ON` at the root configures only `proto`, `core`, and `db`, which
  builds `cms_proto`, `cms_rpc`, and `cms_rpc_tests` without service dependencies.

## 5. `cms::rpc` Helper Surface

- `status.hpp`: `to_grpc_status(const cms::Error&) -> grpc::Status`,
  `from_grpc_status(const grpc::Status&) -> cms::Error`.
- `config.hpp`: `load_runtime_config`, `load_runtime_config_from_env`,
  `validate_runtime_config`, `validate_listen_address`, `service_from_peer_san`,
  `peer_san_for_service`, `service_endpoint`, `make_pg_pool_config`,
  `load_pg_pool_config`.
- `mtls.hpp`: `validate_mtls_file_config`, `make_server_credentials`,
  `make_channel_credentials`. Uses `grpc::experimental::FileWatcherCertificateProvider`
  (available in grpc++ 1.51.1) with a 600-second default refresh interval, and requires and
  verifies client certificates on the server.
- `assertion.hpp`: `AssertionKeySource`, `StaticKeySource`, `JwksKeySource`,
  `parse_jwks_keys`, `CallAuthenticator::verify`, `current_call`,
  `require_current_call`, `AssertionServerInterceptorFactory`,
  `AssertionProvider`, `StaticAssertionProvider`, `AuthAssertionProvider`,
  `stamp_outgoing_metadata`, `AssertionClientInterceptorFactory`.
- `server.hpp`: `RpcServerConfig`, `RpcServer` (`register_service`, `start`,
  `bound_port`, `authenticator`), `set_service_health_status`.
- `client.hpp`: `ChannelConfig`, `make_channel`.

Generated server and client stubs use the canonical `cms::v1` types. A handler obtains the
verified caller with `const auto call = cms::rpc::require_current_call();` and maps failure
through `cms::rpc::to_grpc_status(call.error())`, or calls
`authenticator()->verify(context, "/cms.v1.<Service>/<Method>")` directly.

## 6. Manifest Key Contract (Bank Import)

The Bank git-task manifest parser accepts `task.json` keys: `id`, `title{en,th}`, `topics`,
`difficulty`, `limits{time_ms,memory_used_mb,memory_reserved_mb}`, `checker{kind}`,
`origin{kind}`, optional `task_kind`, `points`, `allowed_languages`, `subtasks[]`,
`statements{en,th}` or `statement_en_markdown`/`statement_th_markdown`,
`examples[{input,output}]`, and `starter_source`.

## 7. Identity, Session, and Build Contract

### 7.1 Teacher Actor Kind

- `proto/cms/v1/common.proto`: `ACTOR_KIND_TEACHER = 5` (additive). Human teaching
  staff is a distinct actor kind from `ACTOR_KIND_SERVICE`.
- `core/include/cms/authz/policy.hpp`: `cms::authz::ActorKind::teacher = 5`;
  `parse_actor_kind("teacher")` returns it and `actor_kind_to_string` returns
  `"teacher"`. `cms::rpc::AuthAssertionProvider` accepts `actor_kind = "teacher"`.
- Policy: `teacher` is a human actor. `can_access_task` and `can_access_classroom`
  evaluate capabilities plus organization/classroom membership or ownership exactly
  like a learner; `teacher` is never an organization admin, never passes
  `can_perform_privileged_control`, and never certifies tasks. Only
  `ActorKind::service` keeps the machine bypass for published/visible reads.
- Service mapping: proto `ACTOR_KIND_TEACHER` must map to
  `authz::ActorKind::teacher`; role checks that test `kind == admin` do not include
  teachers. `auth` emits `actor_kind = "teacher"` for human sessions of teaching
  staff and `actor_kind = "service"` only for machine callers; the gateway forwards
  `"teacher"` for human teacher sessions.

### 7.2 Exempt Methods, Reflection, Concurrency and Deadlines

- Exempt methods (`/cms.v1.AuthService/GetJwks`,
  `/cms.v1.AuthService/MintServiceAssertion`, gRPC health, gRPC reflection and
  `extra_exempt_methods`) skip the PASETO assertion but still require the verified
  mTLS peer SAN to be in `allowed_peer_sans`.
- gRPC reflection is off by default (`RpcServerConfig::enable_reflection = false`).
  `CMS_RPC_ENABLE_REFLECTION` (`1`/`true`/`on` or `0`/`false`/`off`) overrides the
  configured value; any other value fails server start.
- `RpcServer::start` configures the gRPC sync server worker pool:
  `CMS_RPC_NUM_CQS` (default 2, range 2..64), `CMS_RPC_MIN_POLLERS` (default 2,
  range 1..64), `CMS_RPC_MAX_POLLERS` (default 8, `>= min_pollers`, `<= 256`).
  `RpcServerConfig::sync_options` carries per-server overrides; invalid values fail
  server start.
- `JwksKeySource` and `AuthAssertionProvider` apply
  `CMS_RPC_UPSTREAM_DEADLINE_MS` (default 5000, range 100..60000) to the
  `GetJwks` and `MintServiceAssertion` RPCs, or the per-options `rpc_deadline`.
  The JWKS refresh runs outside the cache mutex; valid cached reads continue while
  a refresh is in flight and waiters are bounded by the deadline. Upstream error
  text is never forwarded: callers see `JWKS refresh failed` or
  `assertion mint failed`.

### 7.3 Build Dependency Gate

- `CMS_RPC_BUILD` (cache string, default `AUTO`):
  - `AUTO` builds `proto/` and `cms::rpc` only when pkg-config `grpc++` and
    `protobuf`, `protoc`, `grpc_cpp_plugin` and `grpc++_reflection` are all found;
    otherwise configure continues with a status line and service executables that
    link `cms::rpc` are skipped by their own `if(TARGET cms::rpc)` guards.
  - `ON` requires the same dependencies and fails configure naming every missing
    item.
  - `OFF` skips `proto/` and `cms::rpc`.
- CI without the gRPC toolchain configures cleanly under `AUTO`. To build the
  gRPC targets in CI, the workflow's `BUILD_TOOLS` in `.github/workflows/ci.yml`
  needs the Debian packages
  `libgrpc++-dev protobuf-compiler protobuf-compiler-grpc libprotobuf-dev`
  (pkg-config is already listed). No vcpkg manifest change is required.
