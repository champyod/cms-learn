# deploy/ — single-server deployment contract

This directory is the deployment contract for the C++26 backend (`docs/architecture/backend-spec.md`
section 8, ADR 0084, ADR 0085). Every runtime service is a container; third-party images are pinned
by digest in `docker-compose.yml`, and built services build from digest-pinned Dockerfile bases.
`tools/check-deploy.sh` asserts every rule below on the real compose file and exercises executable
contract tests (guard matrix, issuance smoke, bootstrap SQL, backup failure path, health markers,
manifest hash check); the falsification cases in `tools/falsify/cases/deploy.ts` prove the gate bites.

## Topology

| Service | Image / build | Role |
|---|---|---|
| `proxy` | built from `deploy/proxy` (Caddy 2.11.7 + CrowdSec bouncer + appsec + rate limit) | TLS 1.3, CSP/HSTS, CrowdSec bouncer + AppSec |
| `crowdsec` | `crowdsecurity/crowdsec:v1.8.2` | LAPI, inline `crowdsecurity/appsec-virtual-patching` on 7422 |
| `step-ca` | `smallstep/step-ca:0.29.0` (runs as USER step in /home/step) | runtime-initialized CA, 24h leaf claims |
| `step-ca-issuer` | `smallstep/step-ca:0.29.0` (adds CHOWN, DAC_OVERRIDE, FOWNER) | per-service leaf issuance every 12h |
| `garage` | `dxflrs/garage:v2.1.0` | S3 object store on 3900, v2 replication/consistency config |
| `valkey` | `valkey/valkey:9.0.3` | shared read cache, `allkeys-lfu`, ACL file |
| `nats` | `nats:2.12.2-alpine` | JetStream over the 7 streams in `nats/streams.json` |
| `database` | built from `deploy/postgres` (PostgreSQL 18.6 + WAL-G 3.0.10) | 6 logical databases, WAL archiving |
| `db-bootstrap` | built from `deploy/postgres`, profile `bootstrap` | applies `roles.sql` + `migrate:up` per service |
| `obs-guard` | `busybox:1.37.0` | fail-loud `COMPOSE_PROFILES` guard; every service waits for exit 0 |
| `backup` | built from `deploy/backup` (WAL-G 3.0.10 + restic 0.18.0 + garage CLI) | Garage meta snapshot + data/meta restic snapshot, WAL-G base backup |
| `gateway`, `judge`, `generator` | built from `deploy/services` with `SERVICE=<name>` | real CMake executable targets |
| `auth`, `control`, `bank`, `classroom`, `submission` | built from `deploy/services` with `SERVICE=<name>` | real CMake executable targets (gRPC over mTLS) |
| obs-lean | `victoriametrics:v1.130.0`, `victoria-logs:v1.35.0`, `victoria-traces:v0.9.0`, `grafana:13.3.0`, `otel-collector-lean` | <= 2.5 GiB RAM, 14d logs/traces, 30d metrics |
| obs-apm | `signoz:v0.144.0`, `clickhouse-server:25.8`, `signoz-otel-collector:v0.144.0`, `signoz-schema-migrator:v0.144.0`, `signoz-retention`, `otel-collector-apm` | <= 8 GiB RAM, 14d logs/traces, 30d metrics |

Valkey's image entrypoint starts as root to chown its data directory and drops to the `valkey` user
with `setpriv`; with `read_only: true` and `cap_drop: ALL`, compose returns only `SETUID`, `SETGID`,
and `CHOWN` so that drop works.

Control's `/run/cmslearn` tmpfs is owned by `10001:10001` with mode `0750` so its UDS server can
chmod the socket parent directory; every other service keeps `1777`. `db-bootstrap` and `crowdsec`
receive a writable `/tmp` tmpfs (`mktemp` and Hub upgrade), and `proxy` receives a 16 MiB `/tmp`
for the internal CA truststore install.

### Service buildability (honest state)

`deploy/services/targets.json` is the source of truth for the eight executable CMake targets:
`gateway` (`cms_gateway_server`), `judge` (`cms_judge_worker`), `generator`
(`cms_generate_daemon`), `auth` (`cms_auth_service`), `control` (`cms_control_service`),
`bank` (`cms_bank_service`), `classroom` (`cms_classroom_service`), and `submission`
(`cms_submission_service`). The Dockerfile installs the gRPC/protobuf, libsodium, libpq, OpenSSL,
libcurl, and Drogon build dependencies and installs each target as `/usr/local/bin/cms_<service>`.
Trantor 1.5.28 and Drogon 1.9.14 are built from source in the image from SHA-512 pinned tarballs,
because the distribution Drogon 1.9.0 predates `ResponseStreamPtr`/`newAsyncStreamResponse`, which the
gateway SSE bridge needs. Tree-sitter 0.26.9 and tree-sitter-c 0.24.1 are likewise built from
SHA-512-pinned tarballs, because the distribution tree-sitter 0.22.6 lacks the 0.26 parser API the
classroom similarity engine uses; the C grammar is installed as
`/usr/local/lib/libtree-sitter-c.a` with the upstream header. Licence files for the four
source-built dependencies are installed under `/usr/local/share/doc/<name>/LICENSE`.
`tools/check-deploy.sh` asserts the Dockerfile maps every service to its real target.

The judge image builds pinned nsjail 3.4 (`079d70dda4aa1edd9512cfd25ff1e47e316dc355`) with Kafel 3.4
(`1af0975af45ca4404f357b9a4e1636f53a01bfd3`) at `/usr/sbin/nsjail`, and ships the judge/generator
runtimes on PATH: gcc/g++ 16.2.0 (base image), `python3` 3.13.5-1, `pypy3` 7.3.19+dfsg-2 (PyPy
7.3.19, Python 3.11.11), `openjdk-21-jdk-headless` 21.0.13.1+2-1~deb13u1 (`javac`/`java`
21.0.13.1), and `rustc` 1.85.1+dfsg1-1+deb13u1. The generator image builds both `cms_generate_daemon`
(installed as `/usr/local/bin/cms_generator`) and `cms_generate` (installed as
`/usr/local/bin/cms_generate`), installs the content tree at `/usr/local/share/cms-learn/content`,
and adds simdjson 5.1.0, sqlpp23 0.70, AWS SDK for C++ 1.11.900 (s3 only, static), and Drogon 1.9.14
with `BUILD_ORM=ON`/`BUILD_POSTGRESQL=ON` and the in-tree `000{1,2,4}` patches.

The five gRPC services, the gateway, the judge, and the generator share the mTLS certificate
variables in the compose `x-otel-env` anchor and the identity `cms-<service>` from
`step-ca/claims.json`. Every service receives `CMS_ASSERTION_ISSUER=cms-auth`; the assertion-verifying
services receive the auth endpoint they use. Every `*_ENDPOINT` value in compose is canonical
`https://<service>:8443`: gateway `CMS_GATEWAY_*_ENDPOINT`, control/bank/classroom
`CMS_AUTH_ENDPOINT` (plus classroom `CMS_SUBMISSION_ENDPOINT`), submission `CMS_AUTH_ENDPOINT`,
`CMS_BANK_ENDPOINT`, and `CMS_CLASSROOM_ENDPOINT`, and generator `CMSLEARN_BANK_ENDPOINT`,
`CMSLEARN_CONTROL_ENDPOINT`, and `CMS_AUTH_ENDPOINT`. Services convert an endpoint URL to a gRPC
channel target with the shared `cms::rpc::endpoint_to_target` helper (`https://host:port` or bare
`host:port`; other schemes are rejected). Key files and role passwords arrive only through
`deploy/secrets/`:

- `seal_master_key` (mounted into `auth` and `control`; 32 raw bytes, 64 hex chars, or base64)
- `audit_checkpoint_signing_key` (mounted into `control`; Ed25519 seed or secret key)
- `control.pgpass` (copied to the runtime `PGPASSFILE`; control.pgpass carries both cms_control_app and cms_control_audit_writer lines, because `control` writes the audit log through the audit-writer pool)

The auth pool size is `AUTH_DB_MAX_CONNECTIONS=20` (`CMS_AUTH_DB_MAX_CONNECTIONS`), matching the
`cms_auth_app` connection limit in `postgres/roles.sql`. The gateway consumes judge events through the
submission `StreamJudgeEvents` gRPC stream and declares no direct NATS client
(`CMS_GATEWAY_NATS_URL` is not set in compose). The gateway composes explicit `CMS_GATEWAY_IO_THREADS=2` and `CMS_GATEWAY_WORKERS=8` for its 1.0 CPU / 512 MB limit (2 Drogon IO loop threads and 8 blocking gRPC worker slots; code defaults remain 4 IO / 8 workers when unset). The submission service stores sources in the Garage
bucket `submissions` at key `submissions/<submission_id>/source` and consumes judge events from the
`CMS_JUDGE_EVENTS` NATS stream (`CMS_NATS_URL=nats://nats:4222`). Garage bucket creation is
operator-provisioned, not automated by compose: create `submissions` in addition to `GARAGE_BUCKET`
and allow the `GARAGE_ACCESS_KEY_ID` key read/write on both.

## Judge runtime (NATS production mode)

`judge` runs `cms_judge --mode nats` and holds no PostgreSQL credentials. It consumes
`CMS_JUDGE_JOBS` through the durable `judge-workers` consumer (ack wait 180 s, max deliver 3, max
ack pending 64) and publishes `CMS_JUDGE_EVENTS`; each `ObjectRef` resolves its own Garage bucket.
Compose sets `CMS_NATS_URL=nats://nats:4222`, `CMS_S3_ENDPOINT=http://garage:3900`,
`CMS_S3_REGION=us-east-1`, `AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`,
`CMS_JUDGE_NSJAIL_CONFIG=/etc/cms-learn/nsjail` (mounted read-only from `deploy/nsjail`),
`CMS_JUDGE_NSJAIL_PATH=/usr/sbin/nsjail`, `CMS_JUDGE_CGROUP_ROOT=/sys/fs/cgroup`,
`CMS_JUDGE_SCRATCH_ROOT=/var/lib/cms-learn/work`, `CMS_JUDGE_ACK_WAIT_MS=180000`, and
`CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready`. Judge mounts `/sys/fs/cgroup` read-write with
`cgroup: host`, drops the retired isolate tmpfs (`/tmp` is a 64 MiB writable tmpfs for nsjail), and
runs as `user: "0:0"` inside the container because nsjail creates cgroups under the host-owned cgroup
root. Its healthcheck is `test -f /run/cmslearn/judge-ready`, written after config, manifest, nsjail,
cgroup root, S3, NATS, and consumer readiness; the marker is removed at startup. `security_opt` adds
`apparmor=unconfined` (Ubuntu AppArmor blocks nsjail's `mount(MS_REC|MS_PRIVATE)`) alongside
`seccomp:unconfined` and `no-new-privileges:true`. Judge returns the
sandbox capabilities `SYS_ADMIN`, `SYS_CHROOT`, `SETUID`, `SETGID`, `CHOWN`, `DAC_OVERRIDE`, `FOWNER`,
`NET_ADMIN`, and `SETFCAP` (the last for nsjail's uid_map write under `unshare -Ur`).

## Generator runtime

`generator` runs the NATS daemon `cms_generator` and spawns the worker `/usr/local/bin/cms_generate`;
it holds `DATABASE_URL` and the equal `CMSLEARN_DATABASE_URL` (no embedded password; `PGPASSFILE`
comes from the mounted secret). Compose sets `CMSLEARN_S3_ENDPOINT=http://garage:3900`,
`CMSLEARN_S3_REGION=us-east-1`, `CMSLEARN_S3_BUCKET=${GARAGE_BUCKET:-cms-learn}`,
`CMSLEARN_S3_ACCESS_KEY_ID`/`CMSLEARN_S3_SECRET_ACCESS_KEY`,
`CMSLEARN_CONTENT_ROOT=/usr/local/share/cms-learn/content`, `CMSLEARN_COMMIT` from
`GENERATOR_COMMIT`, `CMSLEARN_SEAL_KEY` from `GENERATOR_SEAL_KEY` (exactly 32 raw bytes; 64 hexadecimal
characters are rejected),
`CMSLEARN_GENERATOR_WORKER=/usr/local/bin/cms_generate`,
`CMSLEARN_GENERATOR_MAX_CONCURRENT_JOBS` (default 2),
`CMSLEARN_GENERATOR_MAX_CONCURRENT_PER_ORG` (default 1),
`CMSLEARN_GENERATOR_MAX_LLM_CALLS_PER_ORG` (default 100), `CMS_GENERATOR_DB_MAX_CONNECTIONS`
(default 8), `CMSLEARN_NATS_URL=nats://nats:4222`, `CMS_NATS_URL=nats://nats:4222`,
`CMSLEARN_BANK_ENDPOINT=https://bank:8443`, `CMSLEARN_CONTROL_ENDPOINT=https://control:8443`,
`CMS_AUTH_ENDPOINT=https://auth:8443`, `CMSLEARN_NSJAIL_PATH=/usr/sbin/nsjail`, and
`CMSLEARN_GENERATOR_READY_FILE=/run/cmslearn/generator-ready`; the optional
`CMSLEARN_GENERATOR_CANCEL_GRACE_MS` is unset. The daemon writes the ready marker after the database
opens and both durable subscriptions are ready; compose healthchecks it with
`test -f /run/cmslearn/generator-ready` (not TCP 8443). Generator waits for `database`, `nats`,
`garage`, `auth`, `bank`, `control`, and `step-ca-issuer` healthy and mounts a 64 MiB writable `/tmp`
tmpfs for the worker sandbox.

`cms_generate --check` validates the worker configuration: it exits 0 with a valid 32-byte seal key
and exits 2 naming every missing key.

Generator operator `.env` keys are in `deploy/.env.example` (`GENERATOR_COMMIT=local`,
`GENERATOR_SEAL_KEY=` with exactly 32 raw bytes and not 64 hex characters, `GENERATOR_MAX_CONCURRENT_JOBS=2`,
`GENERATOR_MAX_CONCURRENT_PER_ORG=1`, `GENERATOR_MAX_LLM_CALLS_PER_ORG=100`,
`GENERATOR_DB_MAX_CONNECTIONS=8`). The generator operator keys are `GENERATOR_COMMIT` and `GENERATOR_SEAL_KEY` in `deploy/.env`; never commit them.

`deploy/nats/streams.json` declares the seven JetStream streams (including `CMS_JUDGE_JOBS`,
`CMS_JUDGE_EVENTS`, `CMS_GENERATOR_JOBS`, `CMS_GENERATOR_CANCEL`, `CMS_DLQ`); compose does not
create them. Provision them from that file against the running NATS (the W17 stack proof under
`tools/bench/stack/` does this on the compose network, so no host `nats` CLI is required). NATS auth
defaults to an empty anonymous include; if the operator defines users in
`deploy/secrets/nats.auth.conf`, the `CMS_NATS_URL`/`CMSLEARN_NATS_URL` values must carry
`nats://user:pass@nats:4222` (URL userinfo only, never argv).

## Observability profiles

`COMPOSE_PROFILES` selects exactly one profile: `obs-lean` or `obs-apm` (default in
`.env.example`: `obs-lean`). `deploy/obs-guard.sh` runs as the one-shot `obs-guard` service with
`restart: "no"`; every other service declares
`depends_on: { obs-guard: { condition: service_completed_successfully } }`, so both profiles, an
unknown entry, or an empty value in production aborts startup instead of leaving a half-started
stack. The profile guard and its exact refusal messages are asserted by `tools/check-deploy.sh`.

`deploy/observability.json` is the single source of truth for each profile's memory budget
(2684354560 bytes for `obs-lean`, 8589934592 bytes for `obs-apm`) and retention (14d logs/traces,
30d metrics). The gate sums compose memory limits against the budget and checks the retention:
`-retentionPeriod` on VictoriaMetrics (30d metrics), VictoriaLogs (14d logs), VictoriaTraces
(14d traces); `obs-apm/retention.yaml` plus `obs-apm/retention.sql` applied by `signoz-retention`.

Each profile has its own OTel collector, reached through the `otel-collector` network alias on 4317:

- `otel/collector-lean.yaml`: metrics -> `victoriametrics:8428`, logs -> `victorialogs:9428`,
  traces -> `victoriatraces:10428` (separate pipelines, one backend per signal).
- Both collectors expose the OTel health_check extension on 13133; the contrib image has no shell, so
  its compose healthcheck runs the collector binary's `validate --config` check. `judge` and
  `generator` probe their ready markers (`test -f /run/cmslearn/judge-ready` and
  `test -f /run/cmslearn/generator-ready`), `signoz-otel-collector` probes its 13133 port with bash,
  and `step-ca-issuer` checks issued cert files.
- `otel/collector-apm.yaml`: metrics/logs/traces -> `signoz-otel-collector:4317`; the SigNoz
  collector (`signoz/signoz-otel-collector:v0.144.0`) exports `clickhousetraces`,
  `signozclickhousemetrics`, and `clickhouselogsexporter` to ClickHouse (`signoz_traces`,
  `signoz_metrics`, `signoz_logs`), with `signoz-schema-migrator:v0.144.0` creating the tables before
  SigNoz starts. `signoz-retention` runs `apply-retention.sh`: it applies `retention.sql`, then checks
  every table in `system.tables` and `SHOW CREATE TABLE` for the 14d/30d TTL, failing when a table is
  missing or the TTL is wrong.

Accepted residual: CrowdSec Hub rules are fetched from the Hub at container start (the `cscli`
version does not support per-item version pins); the engine image is pinned by digest and the rule
set is restricted to the Caddy collection plus `crowdsecurity/appsec-virtual-patching` installed as a
collection (`COLLECTIONS`, with `APPSEC_RULES` empty). CrowdSec has a `/tmp` tmpfs and sets
`NO_HUB_UPGRADE=true`: the data volume holds symlinks into read-only `/staging`, so `cscli hub upgrade`
cannot chtimes them; `cscli hub update` still runs.

## Edge and WAF exemptions

Caddy runs the CrowdSec LAPI bouncer (`crowdsec` directive) and the separate body-inspection AppSec
handler (`appsec` directive) from `hslatman/caddy-crowdsec-bouncer` v0.14.1. The global block sets
`enable_hard_fails` and `appsec_timeout 2s` (its real Caddyfile tokens; `appsec_max_timeout` is
rejected) and deliberately does **not** set `appsec_fail_open`: the plugin defaults to fail closed,
and the bare flag would turn AppSec failures into fail-open. Non-exempt routes run both handlers in order (`order crowdsec first`,
`order appsec after crowdsec`). Hidden paths (`/.*`, `/wp-login.php`, `/xmlrpc.php`) answer 404 in
their own `handle @hidden` block placed before the catch-all so they cannot be shadowed. The AppSec
rule set is scoped to `crowdsecurity/appsec-virtual-patching` (never blanket `crowdsecurity/crs`).
`COLLECTIONS` installs `crowdsecurity/caddy` and `crowdsecurity/appsec-virtual-patching` with
`APPSEC_RULES` empty, and `deploy/crowdsec/appsec-config.yaml` loads `crowdsecurity/base-config` and
`crowdsecurity/vpatch-*` in-band.

`deploy/edge-exemptions.json` and the `@exempt_*` matchers in `Caddyfile` define the only routes
that skip AppSec body inspection: source upload (`POST /submissions`, `POST /api/v1/submissions*`),
roster CSV import, and task statement / announcement authoring. Those routes **still run the
bouncer** (`crowdsec`), and carry compensating controls: body-size caps (1 MiB source/authoring,
2 MiB CSV), per-IP rate limits, and gateway-side MIME/UTF-8 validation plus HTML/MathML sanitization.

## Internal PKI

No CA config or key material is tracked. `deploy/step-ca/claims.json` records the contract
(24h leaf TTL, 12h renewal, one identity `cms-<service>` per service). The image runs as `USER step`
(uid 1000) with `/home/step` as its home and volume; compose mounts `step-ca-data:/home/step` and
sets `STEPPATH=/home/step`. `step-ca` runs `step-ca/init.sh`: on first start it runs `step ca init`
with DNS names `step-ca` and `127.0.0.1` (so the local healthcheck verifies), updates the
`cms-services` provisioner claims directly in the local config with
`step ca provisioner update ... --ca-config /home/step/config/ca.json --x509-min-dur 5m
--x509-default-dur 24h --x509-max-dur 24h` (no admin API call, no nonexistent flags), then starts
`step-ca`. `step-ca-issuer` waits for health and adds only `cap_add: [CHOWN, DAC_OVERRIDE, FOWNER]`:
root under `cap_drop: ALL` needs `DAC_OVERRIDE` to read step's 0600 CA files, and `CHOWN`/`FOWNER`
own the issued leaves. It issues each service's leaf with `step ca certificate ... --not-after 24h`, writes it to
that service's own volume (`step-ca-cert-<service>`), and repeats every 12h. A failed issuance
aborts the pass loudly (no masked `|| printf`); the gate smoke runs the script as root in a
container with `SERVICE_UID=10001` and proves `tls.key` is owned `10001:10001` and readable by that
uid. Each service mounts only its own volume read-only at `/var/lib/cms-learn/tls`, declares
`CMS_MTLS_IDENTITY=cms-<service>`, and reloads certificates via
`grpc++` `FileWatcherCertificateProvider`. No service mounts the container-runtime socket.

## Garage v2

`deploy/garage/garage.toml` uses `replication_factor = 1` and `consistency_mode = "consistent"`
(Garage v2.1.0 rejects the legacy `replication_mode`), declares `root_domain` in both `[s3_api]` and
`[s3_web]`, and points `rpc_secret_file` / `admin_token_file` at `/run/garage-secrets/`. The Garage
image has no shell, so compose bind-mounts the host secret files (`./secrets/garage.rpc`,
`./secrets/garage.admin`) directly to those paths; the image has no `USER`, so compose runs it as
`user: "1001:1001"` and sets `GARAGE_ALLOW_WORLD_READABLE_SECRETS=true`, so the files are mode 0644
like every other secret file; the backup image (uid 999) reads the same files and copies them to 0600
inside the backup container. The three Garage named volumes must be writable by uid 1001; on a fresh
install chown the volume directories to `1001:1001` before starting Garage (an existing cluster
already has them owned by 1001). For the same reason the Garage healthcheck is an exec probe, not `CMD-SHELL`:
`["CMD", "/garage", "-c", "/etc/garage/garage.toml", "status"]` (a `CMD-SHELL` probe fails with
`/bin/sh: no such file or directory`). `garage status` exits 0 while the node reports healthy and
non-zero when no Garage server answers.

`metadata_snapshots_dir = "/var/lib/garage/snapshots"` places `garage meta snapshot` output on its
own writable `garage-snapshots` volume (mounted read-write in `garage`, read-only in `backup`), so
the server-side snapshot never writes into the read-only `garage-meta` backup mount. The backup
image snapshots `data`, `meta`, and `snapshots`, and the restore drill verifies all three trees.

## Backups, PITR, and the restore drill

`deploy/backup/contract.json` is the backup contract:

- PostgreSQL archives WAL continuously through `wal-g wal-push` with `archive_mode = on` and
  `archive_timeout = 300` (RPO <= 5 min, RTO <= 30 min). Retention is time-based, never a backup
  count: `wal-g delete before FIND_FULL <cutoff>` with a 30-day PITR cutoff, plus a monthly archive
  prefix (`WALG_MONTHLY_S3_PREFIX`). The monthly copy is triggered whenever the `last-monthly`
  marker does not name the current month, so a missed first-of-month window catches up on the next
  run; the monthly prefix is pruned at a 90-day cutoff.
- WAL-G encrypts with the offline-private-key PGP public key only. The production and backup hosts
  hold `secrets/walg_pg_public_key.asc`; the private key never appears in compose, a mounted secret,
  or the production scripts.
- **Restic custody (honest boundary)**: restic encrypts client-side, so the backup container holds
  the repository password in `secrets/restic.password` (0644, gitignored), and uses a separate
  append-only offsite S3 credential (`secrets/offsite.s3.access_key_id` and
  `secrets/offsite.s3.secret_access_key`), never the Garage keys. The offsite credential must have
  no delete/list-admin rights. `restic-garage.sh` only runs `restic backup` of Garage `data` and
  `meta` (no `forget`/`prune`); retention and prune run only through `restic-prune.sh` on the
  isolated offline host with separate admin credentials. Residual risk: a compromised backup host
  holding the repository password can read backups uploaded to the offsite target; the delete
  boundary is enforced by the append-only offsite credential, not by withholding the password.
- The daily driver (`deploy/backup/run.sh`) snapshots Garage BEFORE the WAL-G base backup. The
  backup image carries the Garage CLI and the `garage/garage.toml` config; `restic-garage.sh` first
  asks the running Garage server for a consistent metadata snapshot (`garage -c ... meta snapshot`,
  written server-side into the writable `garage-snapshots` volume) and then snapshots `data`,
  `meta`, and `snapshots` (including that snapshot). A `flock` lock in a subshell covers only the backup pass (never the idle sleep);
  one-shot mode exits non-zero when the lock is held. Failures exit non-zero, mark `last-failure`,
  and never `last-success`; `health.sh` fails on a stale success, a newer failure, or a dead
  scheduler.
- `deploy/backup/restore-drill.sh` runs only on the isolated verifier host as an unprivileged user
  under an operator-unlocked offline PGP key gate. It refuses root, a non-empty or out-of-scratch
  `PGDATA`, missing tools (`wal-g`, `restic`, `psql`, `pg_ctl`, `aws`, `garage`, `curl`), and
  missing drill environment (`WALG_S3_PREFIX`, `RESTORE_DRILL_TARGET_TIME`,
  `GARAGE_RPC_SECRET_FILE`, `GARAGE_ADMIN_TOKEN_FILE`); preflight checks all of them. It cleans up
  the scratch server, `PGDATA`, and `GARAGE_RESTORE_DIR` on exit unless `KEEP_SCRATCH=1`; restore
  steps are bounded by the RTO deadline. The full drill fetches the base backup with
  `wal-g backup-fetch`, writes `recovery.signal` + `restore_command` (`wal-g wal-fetch`) +
  `recovery_target_time`, starts the restored server, waits for WAL replay and promotion, measures
  RTO against 1800s, verifies all six logical databases, `audit.audit_log` hash-chain linkage,
  zero resurrected closed-account submissions, restored Garage data + `garage-meta`, starts the
  restored Garage server, and verifies a DB `source_sha256` manifest by fetching each submission
  object over S3 and comparing SHA-256 (a mismatch fails). `--preflight` proves host/key/tool gates.
- `deploy/backup/cms-restore-drill.timer` schedules the drill weekly; `cms-restore-drill.service`
  runs it as `User=cms-drill` with `EnvironmentFile=/etc/cms-learn/restore-drill.env`. The unit
  does not hardcode `RESTORE_DRILL_UNLOCKED=1`; the operator writes that flag into the env file for
  the unlocked run and removes it after.

## Operator files (gitignored)

| File | Content |
|---|---|
| `deploy/.env` | copy of `.env.example`, real values |
| `deploy/secrets/<service>.pgpass` | one libpq password file per database-backed service (`control.pgpass` carries both `cms_control_app` and `cms_control_audit_writer` lines) |
| `deploy/secrets/roles/<role>.password` | one file per role for `db-bootstrap` (`roles.sql`): `auth_migrator`, `auth_app`, `control_migrator`, `control_app`, `control_audit_writer`, `bank_migrator`, `bank_app`, `classroom_migrator`, `classroom_app`, `submission_migrator`, `submission_app`, `generator_migrator`, `generator_app` (13 files) |
| `deploy/secrets/owner.pgpass` | PostgreSQL owner password for backup/bootstrap/restore |
| `deploy/secrets/seal_master_key` | master key material for the auth/control envelope sealer |
| `deploy/secrets/audit_checkpoint_signing_key` | Ed25519 key material for control audit checkpoint signatures |
| `deploy/secrets/walg_pg_public_key.asc` | PGP **public** key for WAL-G |
| `deploy/secrets/restic.password` | restic repository password (backup-host secret) |
| `deploy/secrets/offsite.s3.access_key_id`, `offsite.s3.secret_access_key` | append-only offsite restic credentials |
| `deploy/secrets/step_ca.password`, `step_ca_provisioner.password` | step-ca CA + provisioner passwords |
| `deploy/secrets/garage.rpc`, `garage.admin` | Garage RPC and admin tokens (host files mode 0644, bind-mounted into garage; copied to 0600 in the backup container for the meta snapshot) |
| `deploy/secrets/valkey.password`, `valkey.acl` | Valkey password + ACL file (`aclfile`) |
| `deploy/secrets/nats.auth.conf` | NATS authorization include (mounted secret, no argv secret) |
| `deploy/secrets/clickhouse.password` | ClickHouse/SigNoz password |

### Secret file permissions

Compose mounts file secrets by binding the host file at its host mode, and the services run as
unprivileged users (the eight app services as uid 10001, `nats`, `step-ca`/`step-ca-issuer`,
`valkey`, `garage` as uid 1001, and `backup` as uid 999). Make every file under `deploy/secrets/`
world-readable (0644) with traversable directories (0755). Set the modes once after generating the
files:

```bash
chmod 755 deploy/secrets deploy/secrets/roles
chmod 644 deploy/secrets/*.pgpass \
  deploy/secrets/seal_master_key deploy/secrets/audit_checkpoint_signing_key \
  deploy/secrets/walg_pg_public_key.asc deploy/secrets/restic.password \
  deploy/secrets/offsite.s3.access_key_id deploy/secrets/offsite.s3.secret_access_key \
  deploy/secrets/step_ca.password deploy/secrets/step_ca_provisioner.password \
  deploy/secrets/garage.rpc deploy/secrets/garage.admin \
  deploy/secrets/valkey.password deploy/secrets/valkey.acl deploy/secrets/nats.auth.conf \
  deploy/secrets/clickhouse.password deploy/secrets/roles/*.password
```

`garage.rpc` and `garage.admin` are bind-mounted directly into Garage (uid 1001), and the backup
container (uid 999) also reads them; Garage accepts world-readable files because compose sets
`GARAGE_ALLOW_WORLD_READABLE_SECRETS=true`. Every other file is a compose secret read by a non-root
container user, so 0644 is required; 0600 owned by the operator fails with permission denied for
any reader whose uid is not the owner (uid 10001, `nats`, `step-ca`, `valkey`, `garage`, and
`backup`). The `.env` file stays mode 0600
because only the operator and compose read it.

## First install and checks

```bash
cp deploy/.env.example deploy/.env && chmod 600 deploy/.env   # then fill it
# create the deploy/secrets files listed above (permissions per "Secret file permissions", gitignored)
docker compose --env-file deploy/.env --profile bootstrap run --rm db-bootstrap
docker compose --env-file deploy/.env --profile obs-lean up -d --wait   # or obs-apm
bash tools/check-deploy.sh
bun run check:deploy:falsify
```

`db-bootstrap` applies `deploy/postgres/roles.sql` through stdin `\set` + `\i` (role passwords
never in argv), skips roles when already present, then applies only the `-- migrate:up` section of
each `services/<service>/migrations/*.sql` inside a transaction, recording each version in
`public.schema_migrations`.

The legacy `api`/`objects`/`schema`/`prometheus`/`node-exporter` stack, `stack.template.yml`,
`host.env.example`, and the age-based backup scripts are retired. `deploy/schema`, `deploy/plan`,
`deploy/catalogue`, `deploy/runner`, and `deploy/nsjail` remain for the existing schema/CI tooling
until their owners retire or repoint them.
