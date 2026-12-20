# Single-server deployment — proposal

Goal: everything `cms-learn` needs on **one server**, deployable by one operator, with the security
surface written down rather than assumed. This document is the inventory; the decisions it leaves
open are asked as questions and then recorded in an ADR.

Constraints inherited from the hub, not negotiable here:

- **No host installs, scripts or host environment variables.** OS, kernel and engine patching stays
  operator-manual. Every service is a container; the only host interactions allowed are a read-only
  mount and the cgroup delegation `isolate` already needs.
- **The contest stack is untouched.** Nothing here shares a kernel-time path with `cms-docker`: no
  shared database, no shared network, no shared volumes. If both live on one machine it is as two
  independent compose projects.
- **Students are minors.** Every stored field is justified, every credential is hashed, and the
  approval gate fails closed.
- **30–60 students at launch**, desktop + mobile, TH/EN.

## Sizing

| Resource | Recommendation | Why |
|---|---|---|
| vCPU | 4 | The api and the proxy are idle-mostly; the judge is the sink. One submission ≈ one core for ~1 s |
| RAM | 8 GB | Postgres 1–2 GB, judge worker 2 GB, WAF/proxy/monitoring ~1.5 GB, headroom for build spikes |
| Disk | 80 GB NVMe | images ~6 GB, Postgres small, submissions + logs are the growth |
| Swap | none on the judge path | a swapping judge reports wrong time limits; better to queue |
| Kernel | ≥ 5.15 with cgroup v2 | `isolate` delegation, same shape as the contest worker |

If submissions ever exceed ~5/s sustained, the judge moves to its own box — that is a scale event,
not a launch requirement.

## Service inventory

Only the proxy is publicly bound. Everything else listens on the internal compose network or
`127.0.0.1`, and the judge has **no egress at all**.

| Service | Image | Public | Volume | Limits | Role |
|---|---|---|---|---|---|
| `proxy` | `caddy:2.11.7` (uid 10001, ports 8080/8443 inside; host maps 80/443) | 80/443 | `caddy-data`, `caddy-config` | 0.3 cpu / 256 MB | TLS (ACME), HTTP→HTTPS, HSTS, rate limits, path routing, static caching |
| `api` | `ghcr.io/champyod/cms-learn-api:<sha>` | no | host file (bind, read-only) | 1 cpu / 512 MB | Drogon (C++26) + shared domain core: auth, sessions, progression, serving, and the administrator panel on its own listener |
| `judge` | `ghcr.io/champyod/cms-learn-judge:<sha>` | no | `judge-work`, `judge-data` | 2 cpu / 2 GB, `cgroup: host`, cgroups rw | C++ core + `isolate`; no network |
| `database` | `postgres:18.6` | no | `pgdata` | 1 cpu / 2 GB | Postgres, not published |
| `objects` | `seaweedfs:4.51` (`weed server -s3`) | no | `objectdata` | 0.5 cpu / 512 MB | S3-compatible store: task statements, source, test archives |
| `waf` | `crowdsecurity/crowdsec:v1.8.2` + Caddy bouncer | no | `crowdsec-data` | 0.3 cpu / 256 MB | AppSec CRS rules + IP reputation, ban decisions |
| `metrics` | `prom/prometheus:v3.15.1` | no | `prom-data` | 0.5 cpu / 512 MB | Scrapes API/judge/node exporters |
| `dashboards` | `grafana/grafana:13.3.0` | no (behind proxy + auth) | `grafana-data` | 0.3 cpu / 256 MB | Operator dashboards |
| `node-exporter` | `prom/node-exporter:v1.9.1` | no | `/proc`,`/sys` ro | 0.1 cpu / 64 MB | Host metrics |
| `backup` | `postgres:18.6` (client) + `age` | no | `pgdata` ro | 0.2 cpu / 128 MB | Nightly dump, encrypted, offsite sync, restore drill |

Third-party images are `pinned` in `release.toml` and run by digest. `proxy`, `api` and `judge` are
`built` from this repository instead of pulled: the `ghcr.io/…` names in the table are the tags their
images carry, and nothing publishes them yet — the deploy path below says how they reach a server.

Deliberately absent: no Portainer, no Vault (nothing here needs dynamic secrets at this size), no
Redis unless sessions move there, no Kafka/queue broker (`Postgres` + `FOR UPDATE SKIP LOCKED` is
the queue until measurements say otherwise).

Two surfaces live in the one `api` process, and only the proxy can reach either: the public site on
8080 and the administrator panel on 8081 (`/admin`). The panel is mounted only when the host file names
a panel listener, and it answers only that port — a request for `/admin` on 8080 is a 404, not a
redirect, so the separation is a property of the process rather than of a header the edge sets.

The api image carries the templates, the static assets and the settings catalogue it renders, and the
only thing mounted into the container is the operator's host file. `tools/check-deploy.sh` asserts
both facts: nothing but that file is mounted, and `/admin` reaches the panel port the host file names.

### First run: the service bootstraps itself

A fresh database has no accounts, and the control socket the command line acts through refuses to start
without the system identity. The service therefore ensures both facts at startup, in this order: it
creates `system:bootstrap` if it is absent (silently otherwise), and it creates the first administrator
from `CMSLEARN_BOOTSTRAP_ADMIN` if the database holds no administrator at all. The handle is the local
part of that address, and the start prints it once:

```
cms-api: created the first administrator 'operator'; it holds no password yet
```

The operator's part is one fact, not a command: set `CMSLEARN_BOOTSTRAP_ADMIN` in `deploy/host.env`
before the first boot. A database that already holds an administrator is left untouched — the second
start writes nothing and says nothing, which is the normal steady state rather than an error.

The administrator is created without a credential. Nothing in the tree sets a password on an existing
account yet: the panel's own create-administrator form can, but it needs a signed-in administrator, and
the control socket's `account create-admin` can, but the api image does not carry `cmsctl` yet. Until one
of those lands, the first administrator holds the audit trail and nobody can sign in to the panel as it.

## Security controls, and what each one actually stops

| Layer | Control | Stops | Residual |
|---|---|---|---|
| Transport | Caddy ACME TLS, HSTS, TLS 1.2+ only | passive interception | — |
| Edge | CrowdSec AppSec (CRS) + IP reputation | SQLi/XSS/RCE probes, known-bad IPs | novel payloads get one shot |
| Edge | Caddy rate limit per IP + per session on `/api/auth/*` | credential stuffing, enumeration | distributed slow attacks |
| App | argon2id password hash, per-user salt, 72-byte cap enforced both sides | offline cracking from a dump | — |
| App | Opaque session id in `HttpOnly; Secure; SameSite=Lax` cookie, server-side session row | token theft via JS, CSRF on state-changing POST | — |
| App | CSRF token on forms, `Origin` check on POST | cross-site submission | — |
| App | Domain allowlist (fail-closed) + approval gate | strangers and non-school accounts | — |
| App | Per-account submission rate + queue depth cap | a student DoSing the judge | — |
| Judge | `isolate` namespaces/cgroups/seccomp, no network namespace, rlimits, wall-clock kill | fork bombs, egress, filesystem access, CPU burn | kernel-level escape (shared kernel) |
| Data | Postgres not published, scram auth, per-service role, `REVOKE` on audit tables | lateral access from an api compromise | — |
| Supply | images pinned by digest, Trivy scan gate, `bun audit`, `cargo audit`, SBOM per release | known-vulnerable dependencies | 0-day |
| Audit | append-only `audit_log` rows for auth, approval, content publish | silent privilege use | — |

The judge shares a kernel with everything else; that is the accepted cost of `isolate` over a
microVM (ADR 0001). It is mitigated by: no network namespace, no writable host mounts, non-root user
inside the sandbox, `-Werror`-built C++ core, and the API never forwarding attacker-controlled bytes
to the checker.

## Backups and the restore drill

- Nightly `pg_dump -Fc` inside the database's own image (no client install on the host), piped
  through `age` encryption to a temp path, then synced offsite (S3-compatible or a school NAS).
- Key handling: the `age` public key lives in compose; the private key lives **off the server**. A
  backup that cannot be decrypted without the compromised host is not a backup.
- Retention: `deploy/backup/run.sh` prunes local dumps older than `BACKUP_RETAIN_DAYS` (default 7,
  `deploy/.env.example`) and copies each new dump offsite with `rclone copy`, which never deletes a
  remote file — old offsite dumps persist until an operator prunes them. The
  `backup.retention_daily/weekly/monthly` rows in `docs/settings.md` are catalogue values no job
  reads. Content (`content/`) is in git — not backed up twice.
- **Restore drill**, run before go-live and monthly after: create a scratch database, restore the
  newest dump, run the row-count assertions, drop it. A backup nobody restored is a hypothesis.

## Closing a learner's account

ADR 0064 makes the account's lifetime the retention window: a learner's data lives while the account
exists and ends with it. A guardian reads that rule where the account is made — the signup form
repeats it, and the public page at `/policy` holds the full text. The words are the public setting
`site.retention_notice`; the page is `api/templates/policy.html`, served by `register_policy_route` in
`api/src/page_routes.cpp`. Read the live wording from the page: the sentence below is only the
declared default, and a school that writes its own has said something else.

> A learner's data is kept while the account exists, deleted with it, and a request to remove it
> may be made at any time.

### What an administrator does

The close is one administrator action, `close_account` in `api/src/admin_actions.cpp`, exposed as
`POST /admin/close-account` on the panel listener (`api/src/admin_routes.cpp`) and requiring a panel
session that holds `user:write`. The panel page does not draw a button for it yet, so today the
operator sends the request with the session cookie and the form token the panel already issues:

1. sign in to the panel and open `/admin`; the page carries the form token;
2. `POST /admin/close-account` with `csrf_token=<the page's token>` and `learner_id=<the learner's uuid>`.

A request without the token or without `user:write` is refused; an unknown learner id is refused as
not found; a second close of the same account is refused by name. Do not run the `UPDATE` by hand: the
action writes the audit row below, and a hand update leaves the promise with no record of who asked.

### What is removed, and what stays

`close_account` updates the account row in place (`learner_accounts`):

- the handle becomes `closed-<the account's own id>`, so it reads back as no person and a second
  signup cannot take it (`sign_up` refuses the `closed-` prefix);
- `email`, `email_verified_at`, `password_hash` and `level_id` become NULL;
- `status` becomes `closed`.

The row itself is not deleted, because rows that name this learner as an actor reference it without a
cascade: `audit_events`, `settings`, `settings_plans`, `models` and `elevations` (`deploy/schema/audit.sql`,
`settings.sql`, `model.sql`, `authority.sql`). The children that would cascade if the row were deleted —
`sessions`, `submissions`, `progress` and `learner_tokens` — therefore stay too. In particular the
learner's submitted code stays in `submissions.source`, attached to the tombstoned account id; the close
does not delete it. Progress rows and learner tokens stay as well. `docs/schema.md` records this as a
schema invariant.

### The record that proves who asked

Every close writes one append-only row in `audit_events`: `actor_kind` `admin`, `admin_actor_id` the
administrator whose session asked for it, `invoked_by` `admin_action`, `action` `account.close`,
`subject` the learner id, and `occurred_at`. `UPDATE` and `DELETE` on that table are refused for every
role (`deploy/schema/audit.sql`), so the row is evidence rather than a log that can be tidied later. It
names the administrator who performed the close, not the guardian who requested it — keep the request
itself in the operator's own ticket; the application holds no "requested by" field.

```sql
SELECT occurred_at, admin_actor_id, invoked_by, subject
  FROM audit_events
 WHERE action = 'account.close'
 ORDER BY occurred_at DESC;
```

### The store and the backups

The promise is only partly kept today, and this section says where.

Object storage holds task-authoring artefacts (`generation_artefacts`), keyed by content digest
(`object_key`, `digest`); none of them names or belongs to a learner. The learner's submitted code
lives in `submissions.source` in the database, not in the store. Closing an account therefore has no
store object to destroy, and no code path in this release deletes one. If a later change writes
learner bytes to the store, a named deletion step must be added here and built before the notice can
go on saying what it says.

The backup sidecar (`deploy/backup/run.sh`) dumps the database nightly with `pg_dump -Fc`, encrypts it
with `age`, prunes local dumps older than `BACKUP_RETAIN_DAYS` (default 7, `deploy/.env.example`), and
copies each dump offsite with `rclone copy`, which never deletes a remote file. A dump taken before a
close contains the pre-close handle and address until the redaction step rewrites it:
`deploy/backup/redact-archives.sh` decrypts each archive in `BACKUP_DIR` into a scratch database (whose
name must differ from the live database's), blanks `email` and `email_verified_at` on every closed
learner row, dumps the scratch database again with the same `pg_dump` options and age encryption `run.sh`
uses, and replaces the archive. It is idempotent, and `deploy/backup/restore-drill.sh` proves the result:
a restored closed account that still holds an email fails the drill, and `tools/check-restore.sh` reads
the drill's `closed accounts with an email: N` line and fails the gate when N is not 0.

What that means for the promise: the identifying fields are erased from the live database by the close
and blanked in archived dumps by `deploy/backup/redact-archives.sh`, and the restored-archive assertion
in `deploy/backup/restore-drill.sh` (read by `tools/check-restore.sh`) fails when a closed account's
address survives in an archive. The learner's submitted code stays in the database and in the dumps, and
an offsite copy taken before the redaction pass is rewritten only when the archive directory is redacted
again and the rewritten archive copied back. A school whose notice must promise more than that should
say so in `site.retention_notice`.

## The judge host

The judge is a service of this single server, not a second machine: `judge` in
`deploy/stack.template.yml` (the block at :125-186), rendered into `deploy/docker-compose.yml` and built
from `judge/Dockerfile`. The sizing it fits is the one under §Sizing above (4 vCPU, 8 GB, 80 GB, no swap
on the judge path); the service's own ceiling is 2 CPUs and 2 GB (`deploy/stack.template.yml:183-184`).
If submissions ever exceed about 5/s sustained, the judge moves to its own box — that is a scale event,
not a launch requirement.

### What the operator provides, and what the image carries

Nothing on the judge host is installed by hand. `make upgrade` pulls or builds the pinned `judge` image
from the tag (`release.toml`; `tools/upgrade.sh`), and the image already carries what the runner needs:

- the build stage compiles `cms_judge_run` and `cms_checker_token` with gcc 16.2.0
  (`judge/Dockerfile:11`);
- the runtime installs `isolate` and `g++` from the isolate project's own repository
  (`judge/Dockerfile:41-50`) and keeps the two binaries at `/usr/local/bin` (`judge/Dockerfile:52-53`);
- the entrypoint is the worker loop that runs the runner once per row (`judge/Dockerfile:59`).

What the operator supplies:

- a host kernel ≥ 5.15 with cgroup v2, and the cgroup subtree delegated for isolate
  (`/sys/fs/cgroup/cms-learn-isolate`, the default in `deploy/stack.template.yml:139`); the host-side
  step is item 5 of the checklist below (`docs/infra/single-server.md:257`);
- the judge service's database credential: `cmslearn_judge_user`, created by `deploy/roles.sql:18-38`
  as a member of the `cmslearn_judge` group, with its password in the compose secret
  `judge_db_password` (`deploy/stack.template.yml:38`) that `make first-run` generates once
  (`deploy/README.md:112`). The DSN names the database service, not a host, and carries no password;
  the entrypoint copies the secret to the `PGPASSFILE` libpq reads (`deploy/stack.template.yml:173-179`).

### What it needs that the api host does not

- **The sandbox.** isolate creates namespaces, mounts its box and switches to the box user, so the
  container runs with the eight capabilities named at `deploy/stack.template.yml:147-162`, `cgroup: host`,
  and the three tmpfs trees isolate writes (`:164-171`). Its network has no gateway, so a submission
  cannot reach the internet (`deploy/stack.template.yml:180`; the hardening contract is
  `tools/check-deploy.sh:137-161`).
- **The compile toolchain and the checker.** A task whose checker kind is not `token` is refused by name
  and stays claimable (`judge/src/run_main.cpp:114`); the image ships the token checker
  (`judge/Dockerfile:50-53`).
- **The worker role.** The api's role cannot claim a submission; the judge logs in as
  `cmslearn_judge_user` (above), which is the only role in the `cmslearn_judge` group
  (`deploy/roles.sql:33-38`).
- **PostgreSQL rows, not the object store.** The judge reads the task row and its examples from the
  database (`judge/src/run_main.cpp`, `load_task`) and the judge service has no object-store environment
  or mount (`deploy/stack.template.yml:125-186`). The object store holds task-authoring artefacts keyed by
  digest and is read by the api's routes; it is not part of the judge's health. A deployment that later
  gives the judge stored artefacts would have to add the store and the step here first.

### How a submission reaches it

1. The learner posts to `/tasks/{id}/submit` (`api/src/main.cpp`), and the handler writes one `submissions`
   row with `verdict` NULL (`api/src/submissions.cpp`).
2. The judge loop claims the oldest unjudged row in one statement — `UPDATE … FOR UPDATE SKIP LOCKED` in
   `judge/src/worker.cpp` — and records its worker name and a 5-minute lease (`CLAIM_LEASE`,
   `judge/include/cms/judge/worker.hpp`).
3. The runner compiles and runs the program inside isolate, checks it with `cms_checker_token`, and writes
   the verdict and detail with `finish_submission` (`judge/src/worker.cpp`).
4. The trigger in `deploy/schema/submissions.sql` notifies `cms_verdict`, and the api's listener streams
   the result to the open page (`api/src/verdict_routes.cpp`).

A failed run leaves the row claimed; the lease returns it to the queue, so the loop is what keeps the
worker alive rather than a retry around a wrong invariant (`judge/src/worker.cpp`).

### The shortest health check

After `make upgrade` has the stack up, from the checkout on the server:

```sh
docker compose ps judge                 # state running, no restart loop
docker compose logs --tail=20 judge     # the idle loop prints "no claimable submission"
```

Those two are liveness (`judge/src/run_main.cpp:197`). The end-to-end proof of the path is one real row:
submit one program from the learner page, watch the runner's own line appear in the log

```
submission <id> <task>: verdict <name> (<detail>)
```

(`judge/src/run_main.cpp:217`), and read the row back:

```sh
docker compose exec --user postgres database \
  sh -c 'psql -U postgres -d "$POSTGRES_DB" -c "SELECT verdict, verdict_detail, judged_at
    FROM submissions ORDER BY submitted_at DESC LIMIT 1"'
```

`tools/check-judge.sh` proves the same path with a scratch cluster and stubbed isolate; it is the gate's
proof on a development host, not a check of this deployment. What this document cannot claim: the stack
has not been started in this tree, so the running state on a school host is **unchecked** and the
commands above are the operator's own evidence, not this document's.

### What each step refuses

- `make upgrade` refuses an unpublished image in `release.toml` before it touches the host
  (`deploy/README.md:88-96`).
- `make first-run` refuses a missing `DOMAIN`, `ACME_EMAIL`, `AGE_PUBLIC_KEY` or
  `CMSLEARN_BOOTSTRAP_ADMIN` in one message (`deploy/README.md:94-96`).
- The judge waits while the database is unhealthy (`deploy/stack.template.yml:186`).
- A missing or wrong judge password file makes the entrypoint's `install` fail; the container restarts and
  the log names the missing secret (`deploy/stack.template.yml:173-179`).
- Without the delegated cgroup tree isolate stops at a named step; the run fails and the row returns to the
  queue after the lease.
- A task whose checker kind is not `token` is refused by name and stays claimable
  (`judge/src/run_main.cpp:114`).

## Host metrics (node-exporter)

The node exporter is pinned and part of the rendered stack: `prom/node-exporter:v1.9.1` with its digest at
`deploy/stack.template.yml:319-321`, rendered into `deploy/docker-compose.yml:319-331`. It runs as pinned:
it needs the host PID namespace and the host root filesystem mounted read-only
(`deploy/stack.template.yml:324-326`), both granted by the compose and permitted by the rootful Linux
daemon this stack targets; it is read-only, drops every capability and adds none
(`deploy/stack.template.yml:22-23`, `tools/check-deploy.sh:144`), and Prometheus scrapes it as the `node`
job (`deploy/prometheus/prometheus.yml:18`). `tools/check-deploy.sh` asserts its hardening row and its
memory limit, and `tools/falsify/cases/deploy.ts:142` proves the gate catches the exporter claiming no
memory limit.

What would stop it on a host: a Docker daemon that refuses the host PID namespace or mounting the host
root — rootless Docker or Docker Desktop. This stack targets a rootful Linux daemon, so the service
starts there; on a daemon that refuses those two, it fails to start and the operator sees the `node`
target down. Without it at all, Prometheus shows the `node` target down and Grafana has no machine-level
metrics (CPU, memory, disk, network); the judge and api service targets are unaffected. The running state is
**unchecked** here: the stack was not started in this tree, so this document claims the pin, the rendered
service, the scrape job and the gate — not a running exporter on a school host.

## Deploy path

```
push to master  → CI runs the gates: it builds and tests, and nothing in CI connects to a server
tag vX.Y.Z     → release.toml names the version; the tag's tree fixes every image, by digest or by Dockerfile
operator, on the server → checkout the tag → make upgrade → pull pins, build the service images,
                          migrate the schema, up -d, wait for /healthz
```

What a tag produces: `release.toml` carries the `version` and one entry per image — `pinned` images by
digest (the digest is what runs), `built` images by Dockerfile (the proxy, api and judge images are built
from the tag when the operator's upgrade runs). The rendered `deploy/docker-compose.yml` and the schema
plan in `deploy/plan/` are committed beside it, so a tag names the exact release without a registry
lookup; `bun run check:stack` proves the composed file is what `release.toml` and the template produce.

Where the artifacts live: in git at the tag — `release.toml` (version, per-image refs and digests),
`deploy/docker-compose.yml` (rendered by `tools/render-stack.ts`), `deploy/plan/` with its `CHECKSUMS`.
Pinned images are fetched from the registry their digest names; this repository publishes no image of
its own. The server's own record is `deploy/.previous-compose.yml`, written by the upgrade and gitignored
because it describes one machine.

The operator, on the server:

```bash
cd <checkout>                         # this repository, cloned onto the server
git fetch --tags && git checkout vX.Y.Z
make upgrade                          # tools/upgrade.sh: stack check, record previous, pull, migrate, up -d, /healthz
```

`make upgrade` replaces nothing before its fifth step, and restores `deploy/.previous-compose.yml` when
the switch or the health probe fails; the order and the rollback are themselves gated by `check:upgrade`.
A new box starts with `make first-run`, which needs the operator's `DOMAIN`, `ACME_EMAIL`,
`AGE_PUBLIC_KEY` and `CMSLEARN_BOOTSTRAP_ADMIN` — each named in one refusal when missing — and generates
its secrets into `deploy/secrets/`, `deploy/.env` and `deploy/host.env` (mode 600, gitignored). This
document carries no credential, key path or address: those are the operator's, and `deploy/README.md`
says where each one is kept.

Rollback: the previous stack is recorded by the upgrade and the previous digests stay in git, so
returning to an older release is `git revert` on the commit that changed `release.toml`, then
`bun run tools/render-stack.ts` and `make upgrade` — not a rebuild. Deploys are gated on a tag, never on
every push, and CI holds no route to the server (F-068).

## Operator checklist (host-level, manual by decision)

Run once on a new box, then never automated — this is the part the "no host scripts" rule reserves
for a human:

1. SSH: key-only, `PermitRootLogin no`, non-default port or tailnet-only.
2. Firewall: allow 80/443 (+ SSH from the operator's network only); nothing else published.
3. `unattended` kernel/OS patching stays a calendar event in the operator's own log, not a cron here.
4. Docker: log rotation set, live-restore enabled, cgroup v2 confirmed (`stat -fc %T /sys/fs/cgroup`).
5. cgroup delegation for `isolate` (`/sys/fs/cgroup/cms-learn-isolate`), same shape as the contest worker.
6. Time sync (chrony) — session expiry and rate-limit windows depend on it.
7. Offsite backup credentials + the `age` public key present; private key absent.

## Open decisions

Asked as one question set; each gets recorded in the ADR once chosen:

1. Database engine — Postgres 18 / Postgres 15 (same as the contest stack) / SQLite.
2. Reverse proxy — Caddy / nginx (as the contest stack uses).
3. Session storage — Postgres rows / Redis / signed cookies only.
4. Edge protection — CrowdSec + CRS AppSec / ModSecurity CRS behind nginx / rate limits only.
5. Transactional email for verification — school SMTP relay / API provider / skip email and rely on teacher approval.

Recommended but not yet asked (they follow from the above, and are recorded as defaults so a later
reader can see them as decisions rather than accidents): judge on the same box with the limits above,
nightly encrypted offsite dumps with a monthly restore drill, Prometheus + Grafana for observability,
a tag that names the version with the operator deploying it from the server's own checkout — never CI
reaching the server — and image digests in git for rollback.
