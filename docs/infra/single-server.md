# Single-server deployment

The deployment contract lives in `deploy/` and is asserted by `tools/check-deploy.sh`. This document
is the operator inventory: what runs, what is exposed, what the host provides, and what is still
unverified. The architecture is frozen in `docs/architecture/backend-spec.md` section 8 and ADRs
0075–0085.

## Constraints

- **No host installs, scripts or host environment variables.** OS, kernel and engine patching stay
  operator-manual. Every service is a container; the only host interactions allowed are read-only
  mounts and the cgroup delegation `nsjail` needs.
- **The contest stack is untouched.** No shared database, network or volume with `cms-docker`.
- **Students are minors.** Every stored field is justified, every credential is hashed, and the
  approval gate fails closed.
- **30–60 students at launch**, desktop and mobile, Thai and English.

## Sizing

The compose limits are ceilings; the host must cover the sum of the active profile's limits for a
full parallel burst. Measured sums from the rendered compose:

| Resource | obs-lean | obs-apm | Why |
|---|---|---|---|
| Sum of CPU limits | 11.35 | 13.8 | all active services incl. profile stack and shared services |
| Sum of memory limits | 11,808 MiB (11.53 GiB) | 16,544 MiB (16.16 GiB) | PostgreSQL 1.5 GiB, judge 2 GiB, observability budget <= 2.5 GiB / <= 8 GiB, services |
| Recommended vCPU | >= 12 | >= 14 | at least the sum of CPU limits |
| Recommended RAM | >= 16 GB | >= 24 GB | at least the sum of memory limits plus kernel/page cache headroom |
| Disk | 80 GB NVMe | 120 GB NVMe | images, PostgreSQL, submissions, traces/logs retention (14d/30d), backups |
| Swap | none on the judge path | none on the judge path | a swapping judge reports wrong time limits |
| Kernel | >= 5.15, cgroup v2, unprivileged user namespaces | same | `nsjail` + Kafel + cgroup v2 |

If submissions exceed about 5/s sustained, the judge moves to its own box; that is a scale event, not
a launch requirement.

## Service inventory

Only `proxy` publishes public ports. Every other service listens on the `internal` network (no
gateway) or a loopback-bound operator port; the judge has **no egress at all**.

| Service | Image / build | Public | Limits (cpu / mem) | Healthcheck | Role |
|---|---|---|---|---|---|
| `proxy` | built `deploy/proxy` (Caddy 2.11.7) | 80/443 | 0.3 / 256m | admin config probe | TLS 1.3, CSP/HSTS, CrowdSec bouncer + AppSec |
| `crowdsec` | `crowdsecurity/crowdsec:v1.8.2` | no | 0.3 / 256m | LAPI status | LAPI + inline `crowdsecurity/appsec-virtual-patching` (collection) |
| `crowdsec-init` | `crowdsecurity/crowdsec:v1.8.2` | no | 0.1 / 64m | one-shot (exit 0 required) | registers `caddy-bouncer` for `CROWDSEC_API_KEY` idempotently; `proxy` waits |
| `step-ca` | `smallstep/step-ca:0.29.0` | no | 0.25 / 256m | `step ca health` | runtime-initialized CA, 24h leaf claims |
| `step-ca-issuer` | `smallstep/step-ca:0.29.0` | no | 0.25 / 256m | loop service | issues/renews per-service leaf certs every 12h |
| `pki-init` | `busybox:1.37.0` | no | 0.05 / 32m | one-shot (exit 0 required) | chowns fresh PKI, Garage, and wal-spool volumes before the rootless PKI and Garage start |
| `garage` | `dxflrs/garage:v2.1.0` | no | 0.5 / 512m | `garage status` (exec, no shell) | S3 object store on 3900 (data + meta) |
| `valkey` | `valkey/valkey:9.0.3` (uid 10001, TLS 1.3) | no | 0.25 / 512m | `valkey-cli ping` | shared cache, `allkeys-lfu`, ACL file, mTLS clients |
| `nats` | `nats:2.12.2-alpine` | no | 0.5 / 768m | `/healthz` | JetStream, 5 streams (`deploy/nats/streams.json`) |
| `database` | built `deploy/postgres` (PostgreSQL 18.6 + WAL-G 3.0.10) | loopback 5432 | 1.0 / 1536m | `pg_isready` | 6 logical databases, TLS 1.3, postgres-owned TLS key copy + SIGHUP refresh, continuous WAL archiving |
| `db-bootstrap` | built `deploy/postgres`, profile `bootstrap` | no | 0.25 / 256m | one-shot | applies `roles.sql` + `migrate:up` per service |
| `obs-guard` | `busybox:1.37.0` | no | 0.05 / 32m | one-shot (exit 0 required) | fail-loud `COMPOSE_PROFILES` guard |
| `backup` | built `deploy/backup` (WAL-G + restic 0.18.0 + garage CLI) | no | 0.3 / 256m | marker/failure probe | Garage data+meta snapshot, WAL-G base backup |
| `gateway` | built `deploy/services` (`SERVICE=gateway`) | via proxy | 1.0 / 512m | TCP 8080 | Drogon BFF, zero DB credentials |
| `judge` | built `deploy/services` (`SERVICE=judge`) | no | 2.0 / 2048m | ready file `/run/cmslearn/judge-ready` | nsjail worker (NATS mode), zero DB credentials, internal only |
| `generator` | built `deploy/services` (`SERVICE=generator`) | no | 0.5 / 512m | ready file `/run/cmslearn/generator-ready` | `GeneratorService` gRPC :8443 + Postgres leased queue + `cms_generate` worker |
| `auth`, `control`, `bank`, `classroom`, `submission` | built `deploy/services` (`SERVICE=<name>`) | no | 0.5 / 384–512m | TCP 8443 | gRPC services over mTLS: auth (sessions, TOTP, passkeys, OIDC, PAT), control (config, sealed secrets, audit ledger and checkpoints), bank (task bank, Glicko-2), classroom (LMS-lite, eligibility, similarity), submission (submission store, judge-event stream) |
| obs-lean | VictoriaMetrics v1.130.0, VictoriaLogs v1.35.0, VictoriaTraces v0.9.0, Grafana 13.3.0, `otel-collector-lean` | loopback Grafana | 1.7 / 2080 MiB (incl. shared guard <= 2.5 GiB) | wget health | metrics 30d, logs/traces 14d, separate signal pipelines |
| obs-apm | SigNoz v0.144.0, ClickHouse 25.8, `signoz-otel-collector` v0.144.0, `signoz-schema-migrator` v0.144.0, `signoz-retention`, `otel-collector-apm` | loopback SigNoz | 4.15 / 6816 MiB (incl. shared guard <= 8 GiB) | wget/ping/tcp | 14d logs/traces, 30d metrics; ClickHouse tables via migrator, TTL verified in `system.tables` |

Third-party images are pinned by digest in `deploy/docker-compose.yml`. Built images carry no image
tag; their Dockerfile `FROM` lines are digest-pinned (`deploy/services/Dockerfile`,
`deploy/postgres/Dockerfile`, `deploy/backup/Dockerfile`, `deploy/proxy/Dockerfile`).
`deploy/services/targets.json` is the source of truth for all eight executable CMake targets:
`gateway`, `judge`, `generator`, `auth`, `control`, `bank`, `classroom`, and `submission`. The shared
image builds each service from its target and installs `/usr/local/bin/cms_<service>`. The build
installs the gRPC/protobuf, libsodium, libpq, OpenSSL, libcurl, libjsoncpp, libspdlog, libbrotli,
libc-ares, uuid, zlib and tree-sitter dependencies, and builds Trantor 1.5.28, Drogon 1.9.14,
tree-sitter 0.26.9 and tree-sitter-c 0.24.1 from SHA-512-pinned tarballs (licences installed under
`/usr/local/share/doc/<name>/LICENSE`).

`gateway` and `judge` hold zero PostgreSQL credentials. `gateway` reaches the services over gRPC with
step-ca mTLS and `PASETO v4.public` assertions; `judge` consumes `CMS_JUDGE_JOBS`, reads Garage S3
bundles over the internal network, and publishes `CMS_JUDGE_EVENTS`.

Healthchecks are declared for proxy, CrowdSec, step-ca, step-ca-issuer, Garage, Valkey, NATS,
PostgreSQL, backup, gateway, auth, control, bank, classroom, submission, judge (`/run/cmslearn/judge-ready`),
generator (`/run/cmslearn/generator-ready`), Victoria*, Grafana, SigNoz, ClickHouse, `signoz-otel-collector`, and the two OTel
collectors (the contrib image has no shell, so its healthcheck runs the collector binary's
`validate --config`; both collectors also expose the OTel health_check extension on 13133).
One-shot services (obs-guard, db-bootstrap, signoz-schema-migrator, signoz-retention) have no
healthcheck, and dependency conditions use `service_healthy` where the target has a healthcheck.
Control's `/run/cmslearn` tmpfs is owned by `10001:10001` with mode `0750` for its UDS socket parent;
the other services keep `1777`. `db-bootstrap` and `crowdsec` have a `/tmp` tmpfs for `mktemp` and the
Hub upgrade, `proxy` has a 16 MiB `/tmp` tmpfs for its internal CA truststore install, and `backup`
has a 64 MiB `/tmp` tmpfs for restic temporary packs.

## Service runtime contract

The five gRPC services (auth, control, bank, classroom, submission), the gateway, the judge, and the
generator share the compose `x-otel-env` anchor: mTLS certificate paths
`/var/lib/cms-learn/tls/{tls.crt,tls.key,ca.crt}`, `CMS_ASSERTION_ISSUER=cms-auth`, the per-service
`cms-<service>` identity from `step-ca/claims.json`, `OTEL_EXPORTER_OTLP_ENDPOINT=http://otel-collector:4318`,
`CMS_NATS_CA_FILE`/`CMS_NATS_CERT_FILE`/`CMS_NATS_KEY_FILE`/`CMS_NATS_SERVER_NAME=nats`, and
`CMS_VALKEY_CA_FILE`/`CMS_VALKEY_CERT_FILE`/`CMS_VALKEY_KEY_FILE`/`CMS_VALKEY_SERVER_NAME=valkey`
with `CMS_VALKEY_URL=rediss://valkey:6379`. Every gRPC
service verifies `PASETO v4.public` subject assertions through `CMS_ASSERTION_ISSUER` and the Auth
JWKS, and every assertion audience is the bare target service name. Every `*_ENDPOINT` in compose is
canonical `https://<service>:8443`; services resolve it to a gRPC channel target with the shared
`cms::rpc::endpoint_to_target` helper.

| Service | Outbound endpoints (compose value) | Key material and secrets | Persistence and inputs |
|---|---|---|---|
| `auth` | none (serves JWKS and mint) | `auth_seal_master_key` via `CMS_AUTH_SEAL_MASTER_KEY=/run/secrets/auth_seal_master_key`; `valkey_password` secret via `CMS_VALKEY_PASSWORD_FILE=/run/secrets/valkey_password`; `CMS_AUTH_SIGNING_KID` (`AUTH_SIGNING_KID`), `CMS_AUTH_WEBAUTHN_ORIGIN` (https `DOMAIN`), `CMS_AUTH_DB_MAX_CONNECTIONS` (`AUTH_DB_MAX_CONNECTIONS=20`) | `cms_auth` as `cms_auth_app` (`auth.pgpass`); TLS Valkey login/step-up rate limiters; optional `CMS_AUTH_OIDC_PROVIDERS_FILE`, `CMS_AUTH_DEFAULT_LEARNER_CAPS`, `CMS_AUTH_SESSION_TTL_SECONDS`, `CMS_AUTH_OAUTH_AUDIENCE` (default `cms-api`, expected OAuth token audience), `CMS_AUTH_WEBAUTHN_RP_ID` (default the `CMS_AUTH_WEBAUTHN_ORIGIN` host; empty or containing `/` or a space is rejected) |
| `control` | `CMS_AUTH_ENDPOINT=https://auth:8443` | `control_seal_master_key` via `CMS_CONTROL_SEAL_MASTER_KEY=/run/secrets/control_seal_master_key`; `valkey_password` secret; `audit_checkpoint_signing_key`; `CMS_SEAL_MASTER_KEY_ID`, `CMS_AUDIT_CHECKPOINT_SIGNING_KEY_ID` | `cms_control` as `cms_control_app`; audit writer pool `CMS_CONTROL_AUDIT_DATABASE_URL` as `cms_control_audit_writer` (second `control.pgpass` line); loopback mTLS admin `127.0.0.1:8444` with `CMS_ADMIN_MTLS_OPS_RO_SANS` / `CMS_ADMIN_MTLS_OPS_ADMIN_SANS` explicit `cms-ops-<name>` allowlists |
| `bank` | `CMS_AUTH_ENDPOINT=https://auth:8443` | `valkey_password` secret via `CMS_VALKEY_PASSWORD_FILE` | `cms_bank` as `cms_bank_app` (`bank.pgpass`); Garage S3 bucket `GARAGE_BUCKET`; `L1Valkey` task cache |
| `classroom` | `CMS_AUTH_ENDPOINT=https://auth:8443`, `CMS_SUBMISSION_ENDPOINT=https://submission:8443` | none | `cms_classroom` as `cms_classroom_app` (`classroom.pgpass`); reads cohort sources from submission with a `cms-classroom` service assertion |
| `submission` | `CMS_AUTH_ENDPOINT=https://auth:8443`, `CMS_BANK_ENDPOINT=https://bank:8443`, `CMS_CLASSROOM_ENDPOINT=https://classroom:8443` | none | `cms_submission` as `cms_submission_app` (`submission.pgpass`); `CMS_NATS_URL=nats://nats:4222` for `CMS_JUDGE_EVENTS` (`cms.judge.events.submission.<job_id>`); Garage S3 bucket `submissions` with `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY` (`CMS_S3_BUCKET=submissions`) |
| `generator` | `CMS_AUTH_ENDPOINT=https://auth:8443`, `CMS_BANK_ENDPOINT=https://bank:8443`, `CMS_CONTROL_ENDPOINT=https://control:8443` | `generator_seal_key` via `CMS_GENERATOR_SEAL_KEY_FILE=/run/secrets/generator_seal_key` (32 raw/64 hex/base64; no plaintext env) | `cms_generator` as `cms_generator_app` (`generator.pgpass`); `CMS_GENERATOR_DB_MAX_CONNECTIONS` (default `8`); `CMS_S3_*` for Garage bucket `GARAGE_BUCKET`; `CMS_NATS_URL=tls://nats:4222`; `CMS_GENERATOR_EXECUTION_MODE=delegate` (`local` dev only); `CMS_BANK_ENDPOINT`/`CMS_CONTROL_ENDPOINT`/`CMS_AUTH_ENDPOINT`; `CMS_CONTENT_ROOT=/usr/local/share/cms-learn/content`; `CMS_GENERATOR_WORKER=/usr/local/bin/cms_generate`; `CMS_GENERATOR_READY_FILE=/run/cmslearn/generator-ready`; `CMS_GENERATOR_COMMIT`; Postgres `FOR UPDATE SKIP LOCKED` queue + `LISTEN/NOTIFY generator_wake` + `GeneratorService` gRPC :8443 |
| `judge` | none (NATS only) | none | zero PostgreSQL credentials; `CMS_NATS_URL=nats://nats:4222`; `CMS_JUDGE_JOBS` durable `judge-workers` consumer and `CMS_JUDGE_EVENTS` publisher; `CMS_S3_ENDPOINT=http://garage:3900`, `CMS_S3_REGION=us-east-1`, `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`; `CMS_JUDGE_NSJAIL_CONFIG=/etc/cms-learn/nsjail`, `CMS_JUDGE_NSJAIL_PATH=/usr/sbin/nsjail`, `CMS_JUDGE_CGROUP_ROOT=/sys/fs/cgroup`, `CMS_JUDGE_SCRATCH_ROOT=/var/lib/cms-learn/work`, `CMS_JUDGE_ACK_WAIT_MS=180000`, `CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready`; `--mode nats`; `cgroup: host`, `user: "0:0"` for cgroup writes, `/tmp` 64 MiB tmpfs |
| `gateway` | `CMS_GATEWAY_AUTH_ENDPOINT`, `CMS_GATEWAY_BANK_ENDPOINT`, `CMS_GATEWAY_CLASSROOM_ENDPOINT`, `CMS_GATEWAY_SUBMISSION_ENDPOINT`, `CMS_GATEWAY_ADMIN_ENDPOINT` (all `https://<service>:8443`) | own mTLS leaf + `valkey_password` secret via `CMS_VALKEY_PASSWORD_FILE` | zero PostgreSQL credentials; multiplexed read-only NATS SSE consumer on `cms.judge.events.submission.>`; `L1Valkey` task cache; `nats`/`valkey` reachable on `app-net` |

Every endpoint value is canonical `https://<service>:8443`: gateway `CMS_GATEWAY_*_ENDPOINT`,
control/bank/classroom `CMS_AUTH_ENDPOINT` (plus classroom `CMS_SUBMISSION_ENDPOINT`), submission's
three endpoints, and generator's `CMS_BANK_ENDPOINT`, `CMS_CONTROL_ENDPOINT`, and
`CMS_AUTH_ENDPOINT`. Services convert the URL with `cms::rpc::endpoint_to_target`, which accepts
`https://host:port`, `http://host:port`, a trailing `/`, or bare `host:port` and rejects other
schemes; the gateway keeps its `https://` requirement. `submission` requires all three of its
outbound endpoints at startup and fails closed if any is missing; Auth's `MintServiceAssertion`
allowlist is `cms-gateway`, `cms-control`, `cms-generator`, `cms-submission`, and `cms-classroom`.

Operator-provisioned inputs carried by Wave 7 (documented in `deploy/README.md` and
`deploy/.env.example`):

- `deploy/secrets/auth_seal_master_key` and `deploy/secrets/control_seal_master_key`: 32 raw bytes,
  64 hex characters, or base64 of 32 bytes, read by `auth` through
  `CMS_AUTH_SEAL_MASTER_KEY=/run/secrets/auth_seal_master_key` and by `control` through
  `CMS_CONTROL_SEAL_MASTER_KEY=/run/secrets/control_seal_master_key`; the key id is
  `SEAL_MASTER_KEY_ID` (`seal-mk-1` by default). Previous-key rotation uses
  `CMS_AUTH_SEAL_MASTER_KEY_PREVIOUS` / `CMS_CONTROL_SEAL_MASTER_KEY_PREVIOUS` with
  `CMS_SEAL_MASTER_KEY_PREVIOUS_ID`.
- `deploy/secrets/audit_checkpoint_signing_key`: 32-byte Ed25519 seed or 64-byte secret key for
  `control` audit checkpoint signatures; key id `AUDIT_CHECKPOINT_SIGNING_KEY_ID` (`audit-cp-k1`).
- `deploy/secrets/control.pgpass`: two libpq lines, one for `cms_control_app` and one for
  `cms_control_audit_writer`, because `control` opens both the app pool and the audit-writer pool.
- Secret file modes: compose file secrets are bind-mounted at their host mode, so `scripts/dev-bootstrap.sh`
  writes every file under `deploy/secrets/` (including `garage.rpc`/`garage.admin`, read by Garage uid 1001
  and backup uid 999) as 0644 with directories 0755; `.env` stays 0600. The provisioner password is
  `step_ca_provisioner_password` (underscore), matching compose and step-ca.
- `deploy/.env`: generator keys `GENERATOR_COMMIT=local`, `GENERATOR_EXECUTION_MODE=delegate`,
  `GENERATOR_MAX_CONCURRENT_JOBS=2`, `GENERATOR_MAX_CONCURRENT_PER_ORG=1`,
  `GENERATOR_MAX_LLM_CALLS_PER_ORG=100`, `GENERATOR_DB_MAX_CONNECTIONS=8`; optional
  admin allowlists `CMS_ADMIN_MTLS_OPS_RO_SANS=cms-ops-ro` and
  `CMS_ADMIN_MTLS_OPS_ADMIN_SANS=cms-ops-admin`. The compose generator env is the unified `CMS_*`
  set listed in the table above (plaintext `CMSLEARN_SEAL_KEY` is no longer read).
- Garage buckets: `cms-learn` (or `GARAGE_BUCKET`) for WAL-G archives, task archives, judge and
  generator objects, plus `submissions` for submission source objects at `submissions/<id>/source`.
  The Garage access key in `GARAGE_ACCESS_KEY_ID`/`GARAGE_SECRET_ACCESS_KEY` must be allowed
  read/write on both buckets; bucket creation is operator-provisioned (not automated by compose).
- Auth OIDC: `CMS_AUTH_OIDC_PROVIDERS_FILE` (mounted JSON file) is optional; without it the OIDC
  provider list is empty and local password/passkey/TOTP sign-in still works. The auth
  `CMS_AUTH_WEBAUTHN_ORIGIN` must equal the browser origin the gateway serves (`https://$DOMAIN`).
- NATS: `deploy/nats/streams.json` declares five streams (`CMS_JUDGE_JOBS`, `CMS_JUDGE_EVENTS`,
  `CMS_CONTROL_EVENTS`, `CMS_DOMAIN_EVENTS` including `cms.domain.submission.source_delete`, and
  `CMS_DLQ`); `stack-init-nats` provisions every stream and subject idempotently through the
  JetStream API. Durable consumers: `domain-event-{submission,classroom,bank,control,generator}`,
  `judge-events-submission`, `judge-events-bank`, `judge-events-gateway-<instance>`, and
  `service-config-watcher-<service>-<instance>`. NATS auth defaults to the empty anonymous
  `deploy/secrets/nats.auth.conf`; if users are defined there, the NATS URLs must carry URL userinfo
  (never argv).
- Ready markers: judge and generator write `/run/cmslearn/judge-ready` and
  `/run/cmslearn/generator-ready` (env override `CMS_JUDGE_READY_FILE`,
  `CMS_GENERATOR_READY_FILE`) after their runtime checks pass; compose healthchecks probe the
  files and remove-before-write happens at startup.

The observability-APM chain is end to end: `otel-collector-apm` -> `signoz-otel-collector:4317`
-> ClickHouse exporters (`clickhousetraces`, `signozclickhousemetrics`, `clickhouselogsexporter`)
against `signoz_traces`, `signoz_metrics`, `signoz_logs`; `signoz-schema-migrator` creates the
tables before SigNoz and the collectors start (ClickHouse runs with `cap_add: [CHOWN, SETGID, SETUID]`,
tmpfs `/tmp`, `/etc/clickhouse-server/users.d`, `/var/log/clickhouse-server`, `pids: 2048`, and the
cluster/keeper config `deploy/obs-apm/clickhouse-cluster.xml`). SigNoz keeps `read_only: true` with
`working_dir: /tmp`, `entrypoint: ["/root/signoz", "server"]` and a 32 MiB `/tmp` tmpfs so
`queries.active` is writable. `signoz-retention` applies plain `ALTER TABLE` statements in
`retention.sql` for `signoz_logs.logs_v2`, `signoz_traces.signoz_index_v3` (14d),
`signoz_metrics.samples_v4`, `signoz_metrics.time_series_v4` (30d) and verifies those four tables in
`system.tables` and `SHOW CREATE TABLE`. SigNoz reads ClickHouse through
`SIGNOZ_TELEMETRYSTORE_CLICKHOUSE_DSN`.

The retired stack's `api`, `objects` (SeaweedFS), `schema`, `prometheus`, `node-exporter`, age-based
backup scripts, `stack.template.yml`, and `host.env.example` are no longer part of the deployment.
The legacy `deploy/schema/`, `deploy/plan/`, `deploy/catalogue/`, `deploy/runner/`, and
`deploy/nsjail/` trees remain for their owning tools until those tools are retired or repointed.

## Observability profiles

`COMPOSE_PROFILES` selects exactly one profile: `obs-lean` or `obs-apm`. `deploy/obs-guard.sh` runs
as the one-shot `obs-guard` service with `restart: "no"`, and every other service waits on
`obs-guard` with `condition: service_completed_successfully`; both profiles, an unknown entry, or an
empty value in production abort startup. Budgets and retention values are asserted from
`deploy/observability.json`:

| Profile | Components | Memory target | Retention |
|---|---|---|---|
| `obs-lean` | VictoriaMetrics/VictoriaLogs/VictoriaTraces CE + Grafana OSS + `otel-collector-lean` | <= 2.5 GiB | logs/traces 14d, metrics 30d |
| `obs-apm` | SigNoz + ClickHouse + `signoz-otel-collector` + `signoz-retention` + `otel-collector-apm` | <= 8 GiB | logs/traces 14d, metrics 30d |

Every networked service exports OTLP/HTTP to `otel-collector:4318` (`OTEL_EXPORTER_OTLP_ENDPOINT=http://otel-collector:4318`)
with a bounded non-blocking queue that drops the
oldest spans and increments a drop counter when the collector is unreachable. The `otel-collector`
network alias resolves to the active profile's collector: `otel-collector-lean` routes metrics,
logs, and traces to separate Victoria backends, and `otel-collector-apm` routes all three to
`signoz-otel-collector:4317`. `signoz-retention` applies `deploy/obs-apm/retention.sql` to enforce
14d logs/traces and 30d metrics in ClickHouse.

Accepted residual: CrowdSec Hub rules are fetched from the Hub at container start (the `cscli`
version does not support per-item version pins); the engine image is digest-pinned and the rule set
is restricted to the Caddy collection plus `crowdsecurity/appsec-virtual-patching` installed as a
collection (`COLLECTIONS`, with `APPSEC_RULES` empty and `appsec-config.yaml` loading
`crowdsecurity/base-config` and `crowdsecurity/vpatch-*` in-band); `NO_HUB_UPGRADE=true` avoids
`chtimes` on the read-only `/staging` symlinks in the data volume (`cscli hub update` still runs).

## Edge security

| Control | What it stops | Residual |
|---|---|---|
| Caddy ACME TLS 1.3, HSTS, strict CSP | passive interception, script injection | — |
| CrowdSec LAPI bouncer (`crowdsec`) + separate inline AppSec (`appsec`) with `crowdsecurity/appsec-virtual-patching`, `enable_hard_fails`, `appsec_timeout 2s`, fail-closed default with no `appsec_fail_open` flag | known exploit patterns, repeated offenders, CrowdSec outages fail closed | novel payloads get one shot |
| Scoped AppSec exemptions: `POST /submissions`, `/api/v1/submissions*`, roster CSV import, statement/announcement authoring (bouncer stays on) | false positives on student code and rich content | body inspection skipped on those routes only |
| Compensating controls on exempt routes: 1 MiB source/authoring cap, 2 MiB CSV cap, per-IP rate limits, gateway MIME/UTF-8 validation and HTML/MathML sanitization | oversized uploads, flooding, malformed/smuggled content | — |
| Hidden-path 404 handle ordered before the catch-all | dotfile/WordPress probing | — |
| `step-ca` runtime init + 24h per-service mTLS leaves (`cms-<service>`), 12h renewal, `FileWatcherCertificateProvider`, zero `docker.sock` | impostor East-West hops; near-root host access from containers | — |
| `PASETO v4.public` assertions verified locally (`peer_san`, TTL <= 300s) | replay and mismatched-audience calls | — |
| Per-service DB roles, least-privilege grants, no cross-database FKs | lateral access from one compromised service | — |
| Image digest pinning, SBOM, Trivy CVE/secret/config scan (full tier) | known-vulnerable dependencies | 0-day |

The judge shares a kernel with everything else; that is the accepted cost of `nsjail` over a
microVM. It is mitigated by per-language Kafel seccomp-BPF allowlists, `clone_newnet`, read-only
rootfs, rlimits, cgroup v2 accounting (`cgroup: host`, `seccomp:unconfined`, `apparmor=unconfined`), a separate
checker/interactor sandbox, and zero DB credentials.

Licensing: Garage S3 and Grafana OSS are AGPL-3.0 standalone unmodified containers isolated by
network/process boundaries; SigNoz is MIT outside its `ee/` and enterprise directories (the
Enterprise licence covers `ee/` only and no Enterprise code is enabled here); ClickHouse and Caddy
are Apache-2.0; CrowdSec is MIT engine + free Hub rules; Valkey is BSD-3; restic is BSD-2;
WAL-G/step-ca are Apache-2.0.

## Backups, PITR, and the restore drill

- **WAL-G continuous PostgreSQL PITR**: `archive_mode = on`, `archive_timeout = 300` (RPO <= 5 min,
  RTO <= 30 min), daily base backup. Retention is time-based with `wal-g delete before FIND_FULL`
  cutoffs: a 30-day PITR cutoff and a 90-day monthly prefix (`WALG_MONTHLY_S3_PREFIX`). The monthly
  copy runs whenever the `last-monthly` marker does not name the current month, so a missed
  first-of-month window catches up on the next run. Encryption uses an offline-private-key PGP
  public key; production and backup hosts hold only `deploy/secrets/walg_pg_public_key.asc`.
- **Encrypted restic Garage backups**: daily `restic` snapshots of Garage `data`, `meta`, **and**
  the `garage-snapshots` volume to an offsite repository distinct from the Garage cluster. Before
  restic, the backup container asks the running Garage server for a consistent metadata snapshot
  (`garage meta snapshot`); `metadata_snapshots_dir = "/var/lib/garage/snapshots"` writes it to the
  writable `garage-snapshots` volume (read-write in `garage`, read-only in `backup`), so the
  snapshot never writes into the read-only `garage-meta` mount; the snapshot is included in the
  restic backup.
- **Custody boundary (no two-sided claim)**: restic encrypts client-side, so the backup host holds
  the repository password in `deploy/secrets/restic.password` (0644, gitignored) and a separate
  append-only offsite S3 credential (`deploy/secrets/offsite.s3.access_key_id`,
  `offsite.s3.secret_access_key`) that is not the Garage key. The offsite credential must have no
  delete/prune rights. `restic-garage.sh` runs only `restic backup`; `restic-prune.sh` runs
  `restic forget --prune` only on the isolated offline host with separate admin credentials.
  Residual risk: a compromised backup host holding the repository password can read what it
  uploaded; the delete boundary rests on the append-only offsite credential. ADR 0085's wording
  that the repository password lives offline is not met by this design and is tracked as a closure
  item for the ADR owner.
- **Ordering and locking**: the daily driver snapshots Garage before the PostgreSQL base backup.
  The `flock` single-flight lock is held only for the backup pass in a subshell (never across the
  idle sleep); one-shot mode exits non-zero when the lock is held instead of silently skipping.
  Success writes `last-success`, failure writes `last-failure`; `health.sh` fails on a stale
  success, a newer failure, or a dead scheduler.
- **Weekly restore drill**: runs on an isolated verifier host as unprivileged `cms-drill` under an
  operator-unlocked offline key gate (`deploy/backup/restore-drill.sh`). It refuses root and unsafe
  or non-empty `PGDATA`, requires `wal-g`, `restic`, `psql`, `pg_ctl`, `aws`, `garage`, `curl`,
  checks `WALG_S3_PREFIX`, `RESTORE_DRILL_TARGET_TIME`, `GARAGE_RPC_SECRET_FILE`, and
  `GARAGE_ADMIN_TOKEN_FILE` in preflight, and cleans up the scratch server, `PGDATA`, and
  `GARAGE_RESTORE_DIR` on exit unless `KEEP_SCRATCH=1`; restore steps are bounded by the RTO
  deadline. The full drill fetches the base backup, writes `recovery.signal` + `recovery_target_time`
  + `restore_command` (`wal-g wal-fetch`), starts the restored server, waits for WAL replay and
  promotion while measuring RTO, verifies all six logical databases, `audit.audit_log` hash-chain
  linkage, zero resurrected closed-account submissions, restored Garage `data` + `garage-meta`,
  starts the restored Garage server, and checks a manifest of every submission `source_sha256` by
  S3 fetch (a mismatch fails). `--preflight` proves host/key/tool/env gates without a database.
- **Schedule**: `deploy/backup/cms-restore-drill.timer` (`OnCalendar=weekly`, `Persistent=true`) with
  `cms-restore-drill.service` (`User=cms-drill`,
  `EnvironmentFile=/etc/cms-learn/restore-drill.env`). The unit does not hardcode
  `RESTORE_DRILL_UNLOCKED=1`: the operator prepares the env file with
  `RESTORE_DRILL_OFFLINE_KEY_FILE`, `RESTIC_PASSWORD_FILE`, `WALG_S3_PREFIX`, `PGDATA`,
  `RESTORE_DRILL_TARGET_TIME`, `GARAGE_RPC_SECRET_FILE`, `GARAGE_ADMIN_TOKEN_FILE`, `PGHOST`,
  `PGPORT`, unlocks the key, adds `RESTORE_DRILL_UNLOCKED=1` for that run, enables the timer, and
  removes the unlock flag/file after the run. The exact operator trigger is also documented in the
  unit file.
- **Retention of learner data**: `account_closed` fans out through `cms.domain.auth.account_closed`;
  the auth tombstone, submission deletion, classroom anonymization, and bank rating deletion follow
  backend-spec section 5. The restore drill's zero-resurrected check covers archived dumps.

## Rollout, upgrade, and rollback

1. **Record the running release** before touching anything:
   `cp deploy/docker-compose.yml deploy/.previous-compose.yml` and
   `docker compose --env-file deploy/.env config > deploy/.previous-compose.yml` (the previous
   file stays gitignored).
2. **Fetch/build the new pin set** with `docker compose --env-file deploy/.env build` and
   `docker compose --env-file deploy/.env pull --ignore-buildable`.
3. **Migrate once**: `docker compose --env-file deploy/.env --profile bootstrap run --rm db-bootstrap`.
   On a fresh cluster this applies `deploy/postgres/roles.sql` (via stdin `\set` + `\i`) and only
   the `-- migrate:up` section of each `services/<service>/migrations/*.sql`, recording versions in
   `public.schema_migrations`.
4. **Switch**: `docker compose --env-file deploy/.env --profile obs-lean up -d --wait` (or `obs-apm`).
   `obs-guard` must exit 0 or the services never start. Check `docker compose ps` healthchecks and
   the gateway health endpoint before declaring the release live.
5. **Rollback**: restore `deploy/.previous-compose.yml` over `deploy/docker-compose.yml` and run
   `docker compose --env-file deploy/.env --profile <profile> up -d --wait`; image digests in the
   previous file bring the old release back. Database changes are forward-only; if data must go
   back, restore through the WAL-G PITR drill on the isolated host and point the services at the
   restored cluster, never by editing migrations in place.
6. **Release record**: tag commits carry the digest-pinned compose file and `deploy/plan`; rollback
   is a git revert of the release commit followed by step 1 and step 5, not a rebuild.

## Operator checklist (host-level, manual)

1. SSH: key-only, `PermitRootLogin no`, non-default port or tailnet-only.
2. Firewall: allow 80/443 and SSH from the operator's network only; nothing else published.
3. OS/kernel patching stays a calendar event in the operator's own log.
4. Docker: rootful Linux daemon, log rotation set, live-restore enabled, cgroup v2 confirmed
   (`stat -fc %T /sys/fs/cgroup`).
5. Delegate the cgroup subtree for `nsjail` and confirm unprivileged user namespaces.
6. Time sync (chrony): session expiry, mTLS certificate validity, and rate-limit windows depend on it.
7. Generate the gitignored operator files listed in `deploy/README.md` (`.env`, `secrets/`, role
   password files, step-ca passwords, Garage tokens, Valkey ACL, NATS auth include, offsite
   append-only credentials, restic password, WAL-G public key). Set the modes from `deploy/README.md`
   "Secret file permissions": every secret file 0644 (including `garage.rpc` and `garage.admin`) with
   directories 0755; `.env` stays 0600. Keep the PGP private key off the production host and the
   offline prune/restore admin credentials off the production host.
8. DNS A/AAAA for `DOMAIN` must point at the host before Caddy can issue a certificate.
9. On the isolated verifier host: install `wal-g`, `restic`, `psql`/`pg_ctl`, `aws` CLI, `garage`,
   `curl`, create the unprivileged `cms-drill` user, prepare `/etc/cms-learn/restore-drill.env`
   (including `GARAGE_RPC_SECRET_FILE` and `GARAGE_ADMIN_TOKEN_FILE`; add
   `RESTORE_DRILL_UNLOCKED=1` only for the unlocked run), and enable `cms-restore-drill.timer`.
10. Bring the stack up with `--profile obs-lean up -d --wait` (or `obs-apm`) after the rollout
    migration step; confirm `obs-guard` completed 0, every service with a healthcheck is healthy,
    and verify `https://$DOMAIN/healthz` and CrowdSec bouncer/AppSec metrics.

## Deploy path and verification

The deployment contract is verified by `tools/check-deploy.sh` (docker + python3, run on the build
host) and by the falsification cases in `tools/falsify/cases/deploy.ts`. The legacy
`tools/upgrade.sh`, `tools/first-run.sh`, and the stack-template gates were retired in Wave 6; this
runbook is the operator path.

The static contract gate (`tools/check-deploy.sh`), compose configuration validation, and the
executable contract tests it runs are the static claim; the repeatable live stack proof under
`tools/bench/stack/` records the running-deployment evidence (eight healthy services, nsjail
execution, and one graded end-to-end submission). The stack has not been started on a school host;
step-ca issuance, WAL-G PITR restore, the S3 manifest hash check against a live Garage, k6 load runs,
Trivy scans, and dbmate/squawk migration linting remain separate operator or verifier items.
