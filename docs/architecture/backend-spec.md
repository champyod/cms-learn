# Backend Architecture Specification (Wave 0 Contract Freeze)

Status: accepted · authoritative contract superseding pre-0075 plans, `FEATURES.md`, and ADRs `0001`–`0074`

> [!IMPORTANT]
> This specification and ADRs `0075`–`0085`, as amended by Architecture Council ADRs
> `0086`–`0092` and `0094`, replace all prior backend design plans, `FEATURES.md`
> status projections, and pre-`0075` ADRs where they conflict. The only pre-existing component
> preserved verbatim is the 7-step `generator/` pipeline (`services/generator/migrations/0001_init.sql`
> keeps compatibility with `bigint` identity PKs and restores all 4 intra-DB triggers; `generation_approvals`
> isolates the existing ADR `0073` approval gate without adding new generation stages).

## 1. Service Topology (Pure CMake + C++26)

Eight C++26 services run behind Caddy (with `judge` split into unprivileged `judge-broker` plus
networkless `judge-runner`, and generator LLM HTTP routed through `llm-egress-proxy` per ADR 0086).
The legacy monolith (`api/`, `bank/`, `judge/`, `deploy/schema/`, `api/vcpkg.json`) is retired per
ADR 0092: its trees and the quarantined `services/api`, `services/{bank,judge}/legacy` and `db/schema`
paths are deleted, the service migrations are under `services/*/migrations/`, and the unified CMake
preset matrix is `safety`, `release` and `tidy`.

| Service | Role | Database | Direct DB Access | Connection Limit |
|---|---|---|---|---|
| `gateway` | Drogon HTTP BFF, typed SSR HTML + HTMX + SSE, `/api/v1` JSON/SSE | none | **zero DB credentials** | 0 |
| `auth` | Browser sessions, Passkeys/TOTP/OIDC, PATs, OAuth 2.1, `PASETO v4.public` minting | `cms_auth` | `cms_auth_app` | 20 |
| `control` | Plan/Diff/Apply/Rollback config, sealed secrets, hash-chained `audit.audit_log`, signed checkpoints | `cms_control` | `cms_control_app` + `cms_control_audit_writer` | 10 + 4 |
| `bank` | Hybrid immutable task bank (`git_managed` / `platform_managed`), certification gate, Glicko-2 mastery | `cms_bank` | `cms_bank_app` | 20 |
| `classroom` | LMS-lite orgs, classrooms, rosters, gradebook, 5h Olympiad timers, Tree-sitter similarity | `cms_classroom` | `cms_classroom_app` | 15 |
| `submission` | Configurable scoring policies, immutable `submission_runs`, per-test results, outbox relay | `cms_submission` | `cms_submission_app` | 25 |
| `judge` | Stateless `nsjail` + Kafel `seccomp-BPF` + cgroups v2 runner, full Olympiad suite | none | **zero DB credentials** | 0 |
| `generator` | NATS daemon spawning fresh fork/exec child per job for the existing 7-step pipeline | `cms_generator` | `cms_generator_app` | 8 |

### Transport Contracts

- **East-West Sync**: gRPC + Protobuf (`proto/cms/v1/*.proto`) over HTTP/2 with `step-ca` 24h mTLS
  (`grpc++` `FileWatcherCertificateProvider`; zero `docker.sock` mounting). Unauthenticated RPCs are
  rejected before handler execution (`AuthMetadataProcessor`), and `allowed_peer_sans` defaults empty
  (fail-closed, ADR 0087). Every RPC carries session-bound `x-cms-assertion` (`PASETO v4.public`
  Ed25519 via `libsodium` with claims `{iss, aud, sub, actor_kind, caps, iat, exp, jti, peer_san,
  kid, step_up_exp, auth_method}`, TTL <= 300s, max clock skew 5s), `x-request-id`, and `traceparent`.
  Every mutating RPC carries an `idempotency_key` persisted in the service's `idempotency_keys`
  table (with `expires_at` bounded TTL pruning every 24h, default retention 7 days) inside the same
  PostgreSQL transaction as the domain write.
- **East-West Async**: NATS JetStream over native TLS with per-service ACL credentials via one
  shared Apache-2.0 `nats.c` wrapper in `core/` (JetStream `PubAck` confirmed before marking
  `outbox_events.published_at`, ADR 0088). `nats-bootstrap` provisions streams declaratively from
  `deploy/nats/streams.json` and wires the DLQ advisory bridge. Active post-Wave-3 streams cover
  `CMS_JUDGE_JOBS`, `CMS_JUDGE_EVENTS`, `CMS_CONTROL_EVENTS`, `CMS_DOMAIN_EVENTS` (including
  `cms.domain.submission.source_delete`), and `CMS_DLQ`; `CMS_GENERATOR_JOBS` and
  `CMS_GENERATOR_CANCEL` were retired by ADR 0091 in favor of Postgres `FOR UPDATE SKIP LOCKED` +
  `LISTEN/NOTIFY`.
- **Data-Plane TLS & Network Segmentation (ADR 0087)**: PostgreSQL (`ssl=on`, `hostssl`,
  `sslmode=verify-full`), NATS, Valkey, and Garage (via internal TLS proxy) all require TLS and
  per-service credentials across segmented networks (`edge`, `app-net`, `data-net`, `judge-net`,
  `obs-net`). `gateway` never joins `data-net`; `database` has zero egress.
- **Local Operator Plane (ADR 0090)**: C++26 `cmsctl` connects to `control` over loopback mTLS
  `127.0.0.1:8444` (`proto/cms/v1/admin_uds.proto`) using short-lived per-operator `step-ca` client
  certificates (`cms-ops-<name>`, distinct read-only vs admin/rotate SAN roles), replacing the
  container-trapped `/run/cmslearn/admin.sock` UDS path. `CMS_AUTH_SEAL_MASTER_KEY` and
  `CMS_CONTROL_SEAL_MASTER_KEY` name the separate secret files, and `audit_checkpoint_signing_key`
  is isolated from `control` via a separate signer or offsite WORM anchor.

## 2. Data Stores and Migration Discipline

- **PostgreSQL Cluster (PostgreSQL 15+ required)**: 1 cluster, 6 logical databases (`cms_auth`,
  `cms_control`, `cms_bank`, `cms_classroom`, `cms_submission`, `cms_generator`), 6 migrator roles
  (`cms_<svc>_migrator`), 6 runtime DML-only app roles (`cms_<svc>_app`), plus
  `cms_control_audit_writer` (`INSERT`/`SELECT` only on `audit.audit_log` and every partition). Zero
  cross-database foreign keys; zero blanket `ALTER DEFAULT PRIVILEGES ... GRANT DML` (each migration
  grants explicit least-privilege table/sequence rights; zero DML on `schema_migrations`). Password
  variables load via stdin / `0400` secret file rather than CLI `-v` argv flags.
- **Pool & Timeout Budgets**: Cluster `max_connections` sized >= 130 (role sum 102 + migrators/admin
  headroom). Per-role `statement_timeout`, `idle_in_transaction_session_timeout`, and `lock_timeout`
  are pinned in `deploy/postgres/roles.sql`.
- **Transactional Outbox (identical across all 6 DBs)**: `id`, `aggregate_type`, `aggregate_id`,
  `subject`, `payload_proto_type`, `payload_bytes`, `request_id`, `traceparent`, `attempts`,
  `next_attempt_at`, `last_error`, `created_at`, `published_at`, indexed by
  `(next_attempt_at, id) WHERE published_at IS NULL` so poison rows back off exponentially without
  stalling healthy events.
- **Primary Keys**: `auth`, `control`, `bank`, `classroom`, and `submission` use app-generated UUIDv7
  (`uuid PRIMARY KEY`). `generator` retains `bigint GENERATED ALWAYS AS IDENTITY`.
- **Query & Migrations**: `sqlpp23` over `libpq` plus parameterized `libpq` escape hatch. Per-service
  `dbmate` (MIT) forward SQL migrations, `squawk` lock linter, CI checks keeping `schema.sql` and
  generated `sqlpp23` headers synchronized, and scheduled live schema drift checks.
- **Object Store & Cache**: Garage S3 (**AGPL-3.0**, run as unmodified standalone container) stores
  immutable content-addressed archives, submissions, and generator artefacts referenced by SHA-256
  `ObjectRef`. Valkey (**BSD-3**) backs shared read caching alongside an in-process L1 LRU cache:
  - Namespaces: `bank.task`, `bank.track`, `control.snapshot`, `auth.jwks`, `classroom.meta`.
  - Default TTL: 5 min (`bank.task`/`classroom.meta`), 1 h (`auth.jwks`), invalidated immediately via
    `cms.control.cache.invalidate`.
  - `maxmemory-policy`: `allkeys-lfu`; reconnect flushes local L1 LRU to avoid serving stale entries.

## 3. Web/BFF and UX (`gateway`)

- Drogon HTTP server with a thin async coroutine bridge to gRPC clients and NATS JetStream consumers.
- Dual surface: SSR HTML + HTMX + SSE + focused JS islands, plus versioned `/api/v1` JSON/SSE.
- Typed compile-time auto-escaping C++26 HTML components (`TrustedHtml` restricted exclusively to
  pre-sanitized task statement HTML/MathML and announcement `body_html`, retiring runtime Inja).
- Pre-rendered sanitized Native MathML (`<math>`, zero inline `style=`), enabling strict
  `script-src 'self'; style-src 'self'` CSP headers.
- Multi-language CodeMirror 6 island (~70 KB gzipped, Thai IME and mobile safe, `<textarea>` fallback).
- Single design-token source: `web/tokens.css`. Thai typography invariants remain mandatory:
  body line-height >= 1.45, no uppercase-as-hierarchy, no italic synthesis, and mono font never subset
  by `unicode-range`.

## 4. Edge, Security, and Three-Layer Identity

- **Edge**: Caddy (auto-ACME TLS 1.3, strict CSP/HSTS) integrated with CrowdSec (MIT engine + free
  community Hub rules only) using `crowdsecurity/appsec-virtual-patching`. Exempted body-inspection
  routes (`POST /submissions`, `/api/v1/submissions`, roster CSV import, statement/announcement
  authoring) enforce compensating controls: strict body-size caps (1 MiB source / 2 MiB CSV), MIME
  validation, per-IP/user rate limits, and HTML/MathML sanitization.
- **Layer 1 (Browser)**: Opaque `__Host-` cookie (`HttpOnly; Secure; SameSite=Lax`), 15-30 minute
  silent rotation plus immediate rotation on auth/privilege change, 10s multi-tab grace window,
  family/lineage reuse theft detection, and layered CSRF (`SameSite=Lax` + `Sec-Fetch-Site` Fetch
  Metadata + `Origin` fallback when absent + Synchronizer Token).
- **Layer 2 (`/api/v1`)**: Fine-grained expiring prefixed/checksummed PATs (`cmsl_pat_...`, 32B hash
  at rest, max TTL 366 days) and OAuth 2.1 (`PKCE S256` with single-use `oauth_authorization_codes`,
  `EdDSA` JWT + `JWKS`, rotating refresh tokens). Effective capabilities are strictly the
  intersection of live principal capabilities AND token scopes.
- **Layer 3 (East-West)**: `step-ca` 24h mTLS peer certificates plus locally verified
  `PASETO v4.public` caller assertions (`iss`, `aud`, `sub`, `iat`, `exp`, `jti`, `peer_san`, `kid`,
  TTL <= 300s; `MintServiceAssertion` restricted strictly to `gateway`, `control`, `generator`).
- **Sign-In & AuthZ**: Argon2id (NIST SP 800-63B-4), Passkeys (WebAuthn), TOTP fallback (envelope
  encrypted), single-use recovery codes, 10-15 minute admin step-up elevation, optional multi-provider
  school OIDC SSO requiring `email_verified = true` + matching `oidc_domain`. Shared C++26
  Capability-RBAC + Scoped-ABAC library enforces permissions alongside exact PostgreSQL visibility
  filtering.

## 5. Privacy, Retention, and Erasure Contract

- **`account_closed` fan-out (`cms.domain.auth.account_closed`)**:
  - `auth`: tombstone `principals.email` (`closed-<id>@erased.invalid`) and `display_name`
    (`Closed Account`), set `status = 'closed'` and `closed_at = now()`; delete `oidc_identities`,
    `webauthn_credentials`, `totp_factors`, `recovery_codes`, and `browser_sessions` (clearing
    `user_agent`/`client_ip`); revoke all PATs and OAuth refresh tokens.
  - `submission`: delete the closed learner's `submissions` rows (cascading to `submission_runs`,
    `subtask_results`, `testcase_results` via parent-absent cascade guard) and enqueue deletion of
    unreferenced Garage S3 source objects.
  - `classroom`: remove `student_accommodations` (including sensitive free-text `reason`) and
    `olympiad_timer_sessions`; anonymize or remove `similarity_pairs` referencing closed accounts
    per cohort retention policy.
  - `bank`: delete `user_overall_ratings` and `user_topic_ratings`.
- **Retention TTLs**:
  - `idempotency_keys`: 7 days (pruned daily).
  - `browser_sessions` / `oauth_authorization_codes`: 30 days post-expiry/consumption.
  - `similarity_runs` / `clusters` / `pairs`: 365 days post-term archive (access and review
    decisions audited).
  - `student_accommodations.reason`: restricted strictly to `classroom:manage`, redacted from
    `audit.audit_log`, erased on `account_closed` or 90 days post-term archive.
  - `audit.audit_log` & `audit_checkpoints`: 7 years (immutable, append-only).
  - `WAL-G` / `restic` backups: 30 days PITR / 90 days monthly archives; weekly restore drill checks
    zero resurrected closed-account submissions.
- **Metadata Redaction Allowlist**: `audit.audit_log.metadata_json` and
  `config_versions.snapshot_json` accept allowlisted identifiers/status/digests only — passwords,
  PATs, recovery codes, OIDC tokens, student source code, and health/accommodation free text are
  forbidden.

## 6. Domain Flows and Trust-Zone Diagrams

### 6.1 Submission to `nsjail` Judge to SSE Stream

```mermaid
sequenceDiagram
  autonumber
  box Edge and Web BFF
    participant Browser as Browser (HTMX/SSE)
    participant GW as gateway (zero DB)
  end
  box Core Services and Data
    participant Sub as submission (cms_submission)
    participant S3 as Garage S3
    participant NATS as NATS JetStream
  end
  box Isolated Execution Zone
    participant Judge as judge (zero DB, nsjail)
  end

  Browser->>GW: POST /submissions (cookie + CSRF)
  GW->>Sub: gRPC CreateSubmission (mTLS + PASETO)
  Sub->>S3: PutObject immutable source (sha256)
  Sub->>Sub: TX insert submission, run, outbox_events
  Sub-->>GW: submission_id + run_id
  GW-->>Browser: 201 Accepted + SSE stream handle
  Sub->>NATS: Relay publishes raw JudgeJob + headers to CMS_JUDGE_JOBS
  Judge->>NATS: Pull job (judge-workers, InProgress every 60s)
  Judge->>S3: Fetch source + task bundle (verify sha256)
  Judge->>Judge: Compile + run in nsjail + Kafel + cgroups v2 + testlib
  Judge->>NATS: Publish raw JudgeEvent to cms.judge.events.<job_kind>.<job_id>
  NATS-->>Sub: Persist test/subtask/run results + domain event
  NATS-->>GW: Fan-out live progress
  GW-->>Browser: SSE event stream (per-test updates)
```

### 6.2 Three-Layer Authentication Across East-West gRPC

```mermaid
sequenceDiagram
  autonumber
  box Untrusted Edge
    participant Client as Browser or API Client
    participant Caddy as Caddy + CrowdSec AppSec
  end
  box Web BFF Zone
    participant GW as gateway (Drogon)
  end
  box Identity and Domain Zone
    participant Auth as auth (cms_auth)
    participant Bank as bank (cms_bank)
  end

  Client->>Caddy: HTTPS TLS 1.3 request
  Caddy->>GW: Forward validated request + Sec-Fetch-Site
  alt Browser opaque __Host- cookie
    GW->>Auth: gRPC VerifyBrowserSession (mTLS)
    Auth->>Auth: Validate hash, grace window, family reuse, CSRF/Origin
    Auth-->>GW: SessionContext + PASETO v4.public assertion
  else API PAT or OAuth 2.1 EdDSA JWT
    GW->>Auth: gRPC IntrospectApiCredential (mTLS)
    Auth->>Auth: Intersect live caps AND token scopes
    Auth-->>GW: ActorRef + PASETO v4.public assertion
  end
  GW->>Bank: gRPC GetTask (step-ca 24h mTLS + x-cms-assertion)
  Bank->>Bank: Verify mTLS peer + Ed25519 PASETO locally in us
  Bank->>Bank: Apply Capability-RBAC + Scoped-ABAC + PG visibility
  Bank-->>GW: TaskDetail (sanitized Native MathML)
  GW-->>Client: SSR HTML or /api/v1 JSON
```

### 6.3 Control Plane Plan/Diff/Apply/Rollback, Audit Chain, and `cmsctl` UDS

```mermaid
sequenceDiagram
  autonumber
  box Local Operator Host
    participant Ops as Operator
    participant CLI as cmsctl (C++26)
  end
  box Control Plane Zone
    participant Ctrl as control (cms_control_app)
    participant Audit as cms_control_audit_writer
    participant PG as cms_control PG
  end
  box Fleet Subscribers
    participant NATS as NATS CMS_CONTROL_EVENTS
    participant Svcs as Services (L1 LRU + Valkey)
  end

  Ops->>CLI: cmsctl config plan desired.json
  CLI->>Ctrl: gRPC PlanConfig over /run/cmslearn/admin.sock
  Ctrl->>Ctrl: Derive PeerIdentity via kernel SO_PEERCRED
  Ctrl->>PG: Validate schema, compute Diff + SHA-256 digest
  Ctrl-->>CLI: PlanConfigResponse (plan_id + digest)
  Ops->>CLI: cmsctl config apply --plan plan_id --digest sha256
  CLI->>Ctrl: gRPC ApplyConfig over /run/cmslearn/admin.sock
  Ctrl->>PG: TX insert config_versions, update pointer, outbox_events
  Ctrl->>Audit: Serialized append (advisory lock, INSERT/SELECT only)
  Audit->>PG: INSERT into audit.audit_log monthly partition
  Ctrl->>NATS: Publish raw ControlSnapshotEvent (allow_rollup=false)
  NATS-->>Svcs: Broadcast to service-config-watcher-<svc>-<instance>
  Svcs-->>Svcs: Swap active snapshot + invalidate L1/Valkey
  Ctrl-->>CLI: ApplyConfigResponse (active_version + digest)
  CLI-->>Ops: Verified summary
```

## 7. Domain Contracts Summary

- **`bank`**: Hybrid storage (`git_managed` vs `platform_managed`). Mandatory `judge` certification
  (`certification_records`) enforced by DB trigger before `certified`/`published`, plus snapshot
  immutability trigger. Per-topic and overall Glicko-2 mastery ratings prioritize weakest topics in
  a 60%-75% flow zone inside active track stages.
- **`judge`**: Google `nsjail` + per-language Kafel `seccomp-BPF` + cgroups v2 (`cpu.stat`,
  `memory.peak`, `memory.events`) + `clone_newnet` + read-only rootfs + compile/output limits +
  separate checker/interactor sandbox. Full Olympiad suite: `Batch`, `Interactive`, `IOI Grader-linked`,
  `Output-only`. Languages: `C17` (TOI 22), `C++11`/`C++14`/`C++17` (TOI 22), `C++20` (`gnu++20`,
  IOI 2025/2026), `C++23`, `Python 3` (CPython & PyPy 3), `Java LTS`, `Rust`. Nothing above `testlib`
  re-derives a verdict.
- **`submission`**: Configurable scoring (default IOI Best-Per-Subtask + fail-fast short-circuiting;
  Best-Single-Submission, Binary, weighted subtasks, full-test diagnostics), live NATS-to-SSE,
  immutable `submission_runs` guarded by forward-only state-machine and immutability triggers.
- **`classroom`**: Organizations, dedicated Classroom Pages (`Stream/Announcements`, `Assignments`,
  `People`, `Grades`, `Similarity`), due dates, late policies, accommodations, bulk CSV/SSO rosters,
  formula-safe gradebook CSV export, simulated 5h personal Olympiad timers (server-UTC enforced),
  and local Tree-sitter AST + Winnowing + IDF boilerplate filtering across C, C++, Python, Java, Rust.
- **`control`**: Plan -> Diff -> Apply -> Rollback, `libsodium` `XChaCha20-Poly1305` envelope
  encryption (canonical AAD, dual-key rotation), isolated `audit` schema monthly `RANGE`-partitioned
  `audit_log` (pre-created N+2 months ahead, alert on `audit_log_default` rows), periodic `Ed25519`
  signed checkpoints.
- **`generator`**: Existing 7-step pipeline preserved in `cms_generator` (4 legacy triggers restored;
  `CANCELLED` state added; `generation_approvals` isolates ADR `0073` gate; zero cross-DB FK to
  `bank.tasks`). The daemon claims jobs from the Postgres `FOR UPDATE SKIP LOCKED` lease queue
  (`LISTEN/NOTIFY generator_wake`), serves `GeneratorService` on `:8443`, and runs
  `CMS_GENERATOR_EXECUTION_MODE=delegate` by default.

## 8. Observability, Backups, Licensing, and Proof Bar

- **Web/BFF & Solver UX (`gateway`, ADRs 0089, 0094)**:
  - Drogon HTTP server with bounded read/write shedding pools (`503 Retry-After`) and async gRPC
    callbacks, plus one multiplexed read-only `nats.c` consumer on `cms.judge.events.submission.>`
    bootstrapped with a unary `GetSubmission` Postgres snapshot for multi-viewer live SSE.
  - Official CodeMirror 6 Lezer language packages (`@codemirror/lang-{cpp,python,java,rust}`,
    `@codemirror/commands`, `@codemirror/language`) mapped to all 10 `deploy/nsjail/languages.json`
    tokens (`<textarea>` fallback preserved; unused `react`/`react-dom` removed).
  - Compiled EN/TH UI chrome message catalog and server-side HTMX Markdown/LaTeX -> sanitized
    Native MathML `PreviewStatement` endpoint.
- **Observability (ADR 0092)**: Thin `core/` OTLP/HTTP protobuf exporter reusing `libcurl` +
  `protobuf` (draining `SpanQueue` + RED metrics/logs to `otel-collector:4318`). `COMPOSE_PROFILES`
  guard accepts `obs-lean` (core Compose) and ignores `bootstrap`; `obs-apm` (SigNoz + ClickHouse,
  ~6.8 GiB) lives in opt-in `deploy/docker-compose.apm.yml`.
- **Backups & PITR (ADR 0090)**: Air-gapped `database` writes `WAL-G` PGP-encrypted segments to a
  local spool volume; `backup` mirrors new WAL segments offsite every 1–5 min (`RPO <= 5 min`,
  `RTO <= 30 min`) and runs Garage `restic` every 15–30 min, matching `restore-drill.sh`'s
  offsite-first restore sequence.
- **Edge & Rate Limits (ADR 0092)**: Direct-edge Caddy removes `private_ranges`, overwrites
  incoming `X-Forwarded-For` with `{remote_host}`, and `gateway` pins `CMS_GATEWAY_TRUSTED_PROXIES`
  strictly to Caddy's subnet/IP. `auth` login and step-up rate limiters run in TLS Valkey without
  unauthenticated IP-rotatable victim-account hard lockouts.
- **Licensing Boundary**: Unmodified standalone containers/CLIs under AGPL-3.0 (Garage S3, Grafana
  OSS, `k6`) are isolated by network/process boundaries; OpenJDK (`GPLv2+CE`) runs inside judge
  sandbox images; CrowdSec uses MIT engine + free community Hub rules only; Valkey is BSD-3.
- **Full Proof Bar**: C++26 `-Werror`, ASan + UBSan, `clang-tidy`, CycloneDX/SPDX SBOM + digest
  pinning, live 6-DB/mTLS/NATS/Valkey/Garage E2E, 5-language `nsjail` Kafel security matrix,
  falsification harnesses, `obs-lean` & `obs-apm` deploy contract checks, `WAL-G` PGP PITR restore
  drill, Trivy CVE/secret scan, and `k6` load/soak benchmarks (read p95 <= 50 ms / p99 <= 120 ms,
  submit ACK p99 <= 250 ms, error rate < 0.1% at 100 VUs for 30 min).

## 9. Companion ADRs and Contract Files

- ADRs: `docs/decisions/0075` through `docs/decisions/0085`, plus Architecture Council ADRs `0086`
  through `0092` and `0094` (`0093` reserved by `wave-scheduler`)
- Protobuf v1 contracts: `proto/cms/v1/*.proto` (9 files); Wave 7 additive amendments are
  documented in `docs/architecture/wave7-proto-deltas.md`
- NATS JetStream topology: `deploy/nats/streams.json` (5 streams)
- PostgreSQL bootstrap roles: `deploy/postgres/roles.sql`
- Initial `dbmate` migrations: `services/{auth,control,bank,classroom,submission,generator}/migrations/0001_init.sql`
