# deploy/ — single-server deployment contract

This directory is the deployment contract for the C++26 backend (ADRs 0084–0092). Every runtime
service is a container; third-party images are pinned by digest in `docker-compose.yml` and
`docker-compose.apm.yml`, and built services build from digest-pinned Dockerfile bases.
`tools/check-deploy.sh` asserts every rule below on the real compose files and exercises executable
contract tests (guard matrix, issuance smoke, bootstrap SQL, backup failure path, health markers,
manifest hash check); the falsification cases in `tools/falsify/cases/deploy.ts` prove the gate bites.

## Topology

| Service | Image / build | Role |
|---|---|---|
| `proxy` | built from `deploy/proxy` (Caddy 2.11.7 + CrowdSec bouncer + appsec + rate limit) | TLS 1.3, CSP/HSTS, direct-edge XFF lock (`192.0.2.10`), CrowdSec bouncer + AppSec |
| `crowdsec` | `crowdsecurity/crowdsec:v1.8.2` | LAPI, inline `crowdsecurity/appsec-virtual-patching` on 7422 |
| `crowdsec-init` | `crowdsecurity/crowdsec:v1.8.2` (one-shot, crowdsec-etc/db + profiles.yaml) | idempotently registers the `caddy-bouncer` key `CROWDSEC_API_KEY` with `cscli bouncers add`; `proxy` waits for it |
| `step-ca` | `smallstep/step-ca:0.29.0` (USER step in `/home/step`, `cap_add: [NET_BIND_SERVICE]`) | runtime-initialized CA, 24h leaf claims, exports public `root_ca.crt` |
| `pki-init` | `busybox:1.37.0` (one-shot root, `cap_add: [CHOWN, DAC_OVERRIDE, FOWNER]`) | chowns PKI/data volumes: step-ca data/root `1000:1000`, step-ca-cert-* `10001:10001`, Garage `1001:1001`, wal-spool `999:999` |
| `step-ca-issuer` | `smallstep/step-ca:0.29.0` (`10001:10001`, zero `cap_add`) | rootless leaf issuance every 12h with atomic symlink swap (`mv -Tf`) |
| `garage` | `dxflrs/garage:v2.1.0` | unmodified S3 object store on `garage-net` only |
| `garage-tls` | built from `deploy/garage-tls` (pinned Caddy 2.11.7) | internal TLS 1.3 terminator on `data-net:3900` |
| `valkey` | `valkey/valkey:9.0.3` | shared read cache, `allkeys-lfu`, ACL file, TLS 1.3 (`port 0`, `tls-port 6379`) |
| `nats` | `nats:2.12.2-alpine` | JetStream with native TLS 1.3 and loopback HTTP health |
| `stack-init-garage` | built from `deploy/stack-init` (Garage CLI), `network_mode: service:garage` | idempotent Garage layout/buckets/per-bucket keys over the shared loopback admin API |
| `stack-init-nats` | built from `deploy/stack-init` (stdlib Python TLS), `data-net` | idempotent NATS JetStream streams + DLQ advisory consumer over mTLS (reads plaintext INFO, then TLS) |
| `database` | built from `deploy/postgres` (PostgreSQL 18.6 + WAL-G 3.0.10) | 6 logical DBs, TLS 1.3 (`hostssl`), `2048m` limit, local `wal-spool` |
| `db-bootstrap` | built from `deploy/postgres`, profile `bootstrap` | applies `roles.sql` + `migrate:up` per service over TLS |
| `obs-guard` | `busybox:1.37.0` | fail-loud `COMPOSE_PROFILES` guard (ignores `bootstrap`) |
| `backup` | built from `deploy/backup` (WAL-G 3.0.10 + restic 0.18.0 + garage CLI + awscli) | continuous 1–5 min offsite WAL mirror, 15–30 min Garage restic, daily base backup |
| `llm-egress-proxy` | built from `deploy/llm-egress-proxy` (stdlib Python) | post-DNS public-IP-only HTTPS CONNECT proxy for `generator` |
| `gateway`, `auth`, `control`, `bank`, `classroom`, `submission` | `deploy/services/Dockerfile` target `runtime-slim` | `debian:trixie-slim`, zero compilers, zero nsjail, zero `/src` |
| `judge-broker` | `deploy/services/Dockerfile` target `runtime-slim` (`10001:10001`) | NATS + read-only `judge-ro` Garage key, stages bundles to `judge-work` |
| `judge-runner` | `deploy/services/Dockerfile` target `runtime-judge` (`network_mode: none`, `cgroup: host`) | tailored seccomp profile, zero `NET_ADMIN`, zero keys, delegated `/sys/fs/cgroup/cms-judge` |
| `generator` | `deploy/services/Dockerfile` target `runtime-generator` | internal-only (no `egress`), content tree, zero compilers, zero nsjail |
| `obs-lean` | `victoriametrics`, `victorialogs`, `victoriatraces`, `grafana`, `otel-collector-lean` | `<= 2.5 GiB` RAM, 14d logs/traces, 30d metrics |
| `obs-apm` (`docker-compose.apm.yml`) | `signoz`, `clickhouse`, `signoz-otel-collector`, `signoz-schema-migrator`, `signoz-retention`, `otel-collector-apm` | opt-in overlay, `<= 8 GiB` RAM, 14d logs/traces, 30d metrics |

## Three-tier service images (ADR 0086)

`deploy/services/Dockerfile` splits builds into `deps-base` (cached before copying repo source,
including pinned Apache-2.0 `nats.c` 3.10.1), `deps-generator` (`simdjson` 5.1.0, `sqlpp23` 0.70,
`aws-sdk-cpp` 1.11.900), `deps-nsjail` (`nsjail` 3.4 + `kafel` 3.4), `builder`, `builder-generator`,
`runtime-slim`, `runtime-judge`, and `runtime-generator`. `deploy/services/targets.json` maps every
service to its real CMake target.

Control's `/run/cmslearn` tmpfs is owned by `10001:10001` (`mode=0750`), `database` gets a root-owned `/run/cmslearn` (`mode=0755`) for its postgres-owned TLS copy, `db-bootstrap` and `crowdsec` receive writable `/tmp` tmpfs (`mktemp` and Hub upgrade), `proxy` receives a 16 MiB `/tmp` for the internal CA truststore install, `gateway` gets `/uploads` (32 MiB) and `/tmp` (16 MiB) tmpfs for Drogon uploads, `backup` gets a 64 MiB `/tmp` tmpfs for restic temp packs, and `judge-runner` adds `cgroup: host` (so the read-only rootfs can bind `/sys/fs/cgroup/cms-judge` without an EROFS mountpoint) and `apparmor=unconfined` alongside its tailored seccomp profile so Ubuntu AppArmor permits nsjail `mount(MS_REC|MS_PRIVATE)`.

The judge runtime ships Debian trixie gcc/g++ 14.2.0-19, `python3` 3.13.5-1, `pypy3` 7.3.19+dfsg-2 (PyPy
7.3.19, Python 3.11.11), `openjdk-21-jdk-headless` 21.0.13.1+2-1~deb13u1 (`javac`/`java`
21.0.13.1), and `rustc` 1.85.1+dfsg1-1+deb13u1.

## Segmented networks, native TLS, and rootless PKI (ADR 0087)

The flat `internal` network is replaced by `edge` (`192.0.2.0/28`, `proxy` pinned at `192.0.2.10`),
`app-net`, `data-net`, `garage-net`, `judge-net`, `llm-link`, `obs-net`, and `egress`.

- `gateway` sits only on `edge` and `app-net` (cannot route to PostgreSQL or Garage) and pins
  `CMS_GATEWAY_TRUSTED_PROXIES=192.0.2.10/32`.
- `database` sits strictly on `data-net` (zero egress) with `ssl = on`, `TLSv1.3`, and `hostssl`
  rules in `deploy/postgres/pg_hba.conf`; the local socket is `trust` inside the container-private
  `/var/run/postgresql` tmpfs so the official image's first-boot initdb post-step succeeds without a
  restart.
- `garage` sits strictly on `garage-net`; all clients connect to `https://garage-tls:3900` with
  per-bucket keys (`walg-writer`, `bank-rw`, `submission-rw`, `judge-ro`, `generator-rw`) mounted
  from secret files.
- `nats` serves TLS 1.3 on `:4222`; `valkey` disables cleartext (`port 0`) and serves TLS 1.3 on
  `:6379`.
- Every compose network pins a unique `/28` slice of the documentation range `192.0.2.0/24`: edge
  `192.0.2.0/28`, app-net `192.0.2.16/28`, data-net `192.0.2.32/28`, garage-net `192.0.2.48/28`,
  judge-net `192.0.2.64/28`, llm-link `192.0.2.80/28`, obs-net `192.0.2.96/28`, egress
  `192.0.2.112/28`; no Docker auto-allocation can
  overlap them.
- `pki-init` (root one-shot) chowns the fresh named volumes before the rootless PKI starts:
  `step-ca-data`/`step-ca-root` to `1000:1000`, all 14 `step-ca-cert-*` volumes to `10001:10001`, and
  the three Garage volumes to `1001:1001`, and `wal-spool` to `999:999`. `step-ca` and `garage` wait
  for it.
- `step-ca` returns only `NET_BIND_SERVICE` because the image's `step-ca` binary carries a file
  capability that fails with EPERM under `cap_drop: ALL` when absent from the bounding set.
- `step-ca-issuer` runs as `10001:10001` with zero added capabilities, mounts only public
  `root_ca.crt` from `step-ca-root`, and swaps leaf certificate generations atomically via symlink
  (`mv -Tf`).
- Leaf keys are `0640` owned by `10001:10001`: app services, `judge-broker`, `generator`, `garage-tls`,
  and `stack-init` run as uid 10001; `database`, `nats`, and `backup` join group 10001; `valkey` runs as
  uid 10001. `database` runs as root only to copy the current cert/key into its `/run/cmslearn` tmpfs
  as postgres-owned files (`tls.key` 0600), refreshes the copy and sends SIGHUP every 5 minutes so a
  12h renewal is picked up, then execs the official `docker-entrypoint.sh`.
- Secret file modes: `scripts/dev-bootstrap.sh` writes every file under `deploy/secrets/` as 0644
  (including `garage.rpc`/`garage.admin`; Garage runs as 1001 with `GARAGE_ALLOW_WORLD_READABLE_SECRETS`
  and backup uid 999 reads the compose secrets), directories 0755, and `deploy/.env` 0600. The
  provisioner password is `step_ca_provisioner_password` (underscore), matching compose and step-ca.

## Edge XFF lock (ADR 0092)

`deploy/Caddyfile` removes `trusted_proxies static private_ranges` and overwrites incoming
`X-Forwarded-For` with `{remote_host}` on every `reverse_proxy gateway:8080` block.

## Control plane, split keys, and operator mTLS (ADR 0090, ADR 0091)

- `auth_seal_master_key` and `control_seal_master_key` are separate secret files.
  `auth` reads `CMS_AUTH_SEAL_MASTER_KEY=/run/secrets/auth_seal_master_key`; `control` reads
  `CMS_CONTROL_SEAL_MASTER_KEY=/run/secrets/control_seal_master_key` (file paths, never key
  material in env). Optional rotation files are `CMS_AUTH_SEAL_MASTER_KEY_PREVIOUS` /
  `CMS_CONTROL_SEAL_MASTER_KEY_PREVIOUS` with `CMS_SEAL_MASTER_KEY_PREVIOUS_ID`; the primary key id
  stays `CMS_SEAL_MASTER_KEY_ID` (`SEAL_MASTER_KEY_ID=seal-mk-1`).
- `control.pgpass carries both cms_control_app and cms_control_audit_writer lines` (append-only
  audit-writer pool).
- `control` serves operator RPCs over loopback mTLS (`127.0.0.1:8444`) instead of a container-local
  Unix socket: `CMS_ADMIN_MTLS_LISTEN_ADDR=0.0.0.0:8444` inside the container, published only as
  `127.0.0.1:8444:8444`. The explicit operator SAN allowlists are
  `CMS_ADMIN_MTLS_OPS_RO_SANS` (read-only: WhoAmI/DiffConfig/VerifyAuditChain/GetServiceHealth) and
  `CMS_ADMIN_MTLS_OPS_ADMIN_SANS` (PlanConfig/ApplyConfig/RollbackConfig/RotateSealKey/
  CreateAuditCheckpoint); entries are `cms-ops-<name>` and empty lists fail closed. Their role map
  lives in `deploy/step-ca/claims.json` (`operators`).
- Operator certificates are short-lived step-ca leaves with SAN `cms-ops-<name>` (e.g.
  `step ca certificate cms-ops-alice ops.crt ops.key --san cms-ops-alice --ca-url https://step-ca:9000
  --root root_ca.crt --provisioner cms-services --provisioner-password-file provisioner.pw --not-after 1h`).
  `cmsctl` reads `CMSCTL_ADMIN_ENDPOINT` (default `127.0.0.1:8444`),
  `CMSCTL_MTLS_CERT_FILE`/`CMSCTL_MTLS_KEY_FILE`/`CMSCTL_MTLS_CA_FILE`, and `CMSCTL_SERVER_SAN`
  (default `cms-control`).
- NATS and Valkey clients share the `x-otel-env` TLS env:
  `CMS_NATS_CA_FILE`/`CMS_NATS_CERT_FILE`/`CMS_NATS_KEY_FILE`/`CMS_NATS_SERVER_NAME`,
  `CMS_VALKEY_CA_FILE`/`CMS_VALKEY_CERT_FILE`/`CMS_VALKEY_KEY_FILE`/`CMS_VALKEY_SERVER_NAME`, plus
  `CMS_VALKEY_URL=rediss://valkey:6379`. `auth`, `control`, `bank`, and `gateway` also mount the
  `valkey_password` secret at `/run/secrets/valkey_password` and set
  `CMS_VALKEY_PASSWORD_FILE=/run/secrets/valkey_password` (no plaintext password in env). `nats` and
  `valkey` join `app-net` alongside `data-net` so `gateway` reaches them while staying off
  `data-net`.
- `generator` mounts `/run/secrets/generator_seal_key` (no plaintext `GENERATOR_SEAL_KEY` env var),
  runs internal-only with `HTTPS_PROXY=http://llm-egress-proxy:3128`, and uses unified `CMS_*`
  environment variables (`CMS_GENERATOR_READY_FILE=/run/cmslearn/generator-ready`).
  `CMS_GENERATOR_EXECUTION_MODE` is `delegate` by default (`GENERATOR_EXECUTION_MODE=delegate`) and
  `local` is the explicit dev-only mode; untrusted compilation/execution goes to the judge.
- NATS JetStream declares five streams: `CMS_JUDGE_JOBS`, `CMS_JUDGE_EVENTS`, `CMS_CONTROL_EVENTS`,
  `CMS_DOMAIN_EVENTS` (including `cms.domain.submission.source_delete`), and `CMS_DLQ`.
  `CMS_GENERATOR_JOBS` and `CMS_GENERATOR_CANCEL` were retired per ADR 0091 (Postgres `FOR UPDATE
  SKIP LOCKED` + `LISTEN/NOTIFY`); `stack-init-nats` applies every stream subject from
  `deploy/nats/streams.json`. Durable consumers are `domain-event-submission`,
  `domain-event-classroom`, `domain-event-bank`, `domain-event-control`, `domain-event-generator`,
  `judge-events-submission`, `judge-events-bank`, `judge-events-gateway-<instance>`, and
  `service-config-watcher-<service>-<instance>`. Per-service NATS ACLs live in the operator-managed
  `deploy/secrets/nats.auth.conf` (never in argv): judge-broker consumes `CMS_JUDGE_JOBS` and
  publishes `cms.judge.events.*`; gateway reads only `cms.judge.events.submission.>`; domain
  consumers read `cms.domain.>` and control fan-out reads `cms.control.>`.
- Every networked service exports OTLP/HTTP to `OTEL_EXPORTER_OTLP_ENDPOINT=http://otel-collector:4318`
  (the thin exporter posts `/v1/traces` and `/v1/metrics`; `judge-runner` is `network_mode: none`).
- `judge-broker` and `judge-runner` both expose `CMS_JUDGE_READY_FILE=/run/cmslearn/judge-ready`
  and share `judge-work` (`/var/lib/cms-learn/work/handoff`).
- `stack-init-garage` shares Garage's network namespace so the garage CLI reaches the admin API at
  `127.0.0.1:3903`; `stack-init-nats` runs on `data-net` with the `stack-init` leaf cert. `backup`,
  `auth`, `control`, `bank`, `classroom`, `submission`, `judge-broker`, and `generator` wait for both
  completions.
- `crowdsec-init` runs on `edge` with the `crowdsec-etc`/`crowdsec-db` volumes and `profiles.yaml` and registers `caddy-bouncer` for
  `CROWDSEC_API_KEY` idempotently; `proxy` waits for it and CrowdSec healthy before starting.
- Every service endpoint uses the canonical format `https://<service>:8443`.

## Backups, local WAL spool, and restore drill (ADR 0085, ADR 0090)

- PostgreSQL writes PGP-encrypted WAL-G segments to the local `wal-spool` volume (zero egress,
  `archive_timeout = 300`).
- `backup` mirrors `wal-spool` offsite every 1–5 min (`WAL_MIRROR_INTERVAL_SECONDS=180`), runs
  Garage `restic` snapshots every 15–30 min (`GARAGE_RESTIC_INTERVAL_SECONDS=1200`), and runs the
  daily pass with Garage snapshot before the WAL-G base backup.
- `deploy/backup/restore-drill.sh` verifies offsite-first PITR restore, all six logical databases,
  `audit.audit_log` hash chain, zero resurrected closed-account submissions, Garage `data`/`meta`/
  `snapshots` restore, and S3 manifest SHA-256 checks.

## Local development and checks

```bash
make dev-up                                # runs scripts/dev-bootstrap.sh + obs-lean dev overlay
docker compose -f deploy/docker-compose.yml --env-file deploy/.env --profile bootstrap run --rm db-bootstrap
docker compose -f deploy/docker-compose.yml -f deploy/docker-compose.apm.yml --env-file deploy/.env --profile obs-apm up -d --wait

`obs-apm` overlay: ClickHouse gets `cap_add: [CHOWN, SETGID, SETUID]`, tmpfs `/tmp`,
`/etc/clickhouse-server/users.d`, `/var/log/clickhouse-server`, `pids: 2048`, and the cluster/keeper
config `deploy/obs-apm/clickhouse-cluster.xml` (`remote_servers cluster`, embedded `keeper_server` on
9181, `zookeeper`, `distributed_ddl`). SigNoz keeps `read_only: true`, runs with `working_dir: /tmp`
and `entrypoint: ["/root/signoz", "server"]` on a 32 MiB `/tmp` tmpfs so `queries.active` is writable.
`retention.sql` uses plain `ALTER TABLE` (no `IF EXISTS` in ClickHouse) for `signoz_logs.logs_v2`,
`signoz_traces.signoz_index_v3` (14d) and `signoz_metrics.samples_v4`, `time_series_v4` (30d);
`apply-retention.sh` verifies those four tables in `system.tables`.

Control's `/run/cmslearn` tmpfs is owned by `10001:10001` (`mode=0750`), `database` gets its own
postgres-owned TLS copy under a root-owned `/run/cmslearn`, `db-bootstrap` and `crowdsec` receive
writable `/tmp` tmpfs (`mktemp` and Hub upgrade), `proxy` receives a 16 MiB `/tmp` for the internal CA
truststore install, `backup` gets a 64 MiB `/tmp` tmpfs for restic temp packs, and `judge-runner` adds
`cgroup: host` and `apparmor=unconfined` alongside its tailored seccomp profile so Ubuntu AppArmor
permits nsjail `mount(MS_REC|MS_PRIVATE)`.
bash tools/check-deploy.sh
bun run check:deploy:falsify
```
