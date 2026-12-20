#!/usr/bin/env bash
# Deployment gate.
#
# The compose file is a security contract as much as a description of services, so it is checked the
# same way the content is: by asserting the invariants that make it safe, and by proving the check
# fails when one is broken (tools/falsify/cases/deploy.ts).
#
# What is asserted:
#   1. nothing but the proxy publishes a port on a public interface
#   2. the operator-only surfaces (database, dashboards) are bound to loopback
#   3. the `internal` network really has no gateway
#   4. the judge is attached to internal networks only — a submission must not reach the internet
#   5. every image is pinned to a version or digest, never `latest`
#   6. no service runs with privilege escalation enabled (the judge is the documented exception)
#   7. the Caddyfile the proxy would run is accepted by the proxy binary that will run it
#   8. /admin is routed to the panel listener the host file names, and nothing else is
#   9. the api image carries what it renders: the only thing mounted into it is its host file
#  10. the Prometheus config is valid for the Prometheus version pinned in compose
#  11. every service has a read-only root filesystem, drops every capability, adds back exactly the
#      capabilities its own job needs, sets no-new-privileges, and has memory, CPU and process limits
#  12. every writable path inside a container is a named volume or a bounded tmpfs, and every bind
#      mount is read-only except the judge's cgroup tree
#  13. the proxy binary carries no file capability, which a dropped bounding set would turn into an
#      exec failure
#  14. every image release.toml calls built has a service with a build section naming its context, and
#      compose actually builds one — a built image with no build block is silently never made
#  15. the upgrade's switch waits for the release's services, not for the backup sidecar, whose first
#      dump has not happened yet on a fresh deployment
#  16. the edge's AppSec listener is wired: the datasource, its config and the remediation profile are
#      mounted, the CRS rules are installed, and the Caddyfile's appsec_url port is the one the
#      datasource listens on — a mismatch is a finding, never a silent fallback
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
deploy="${DEPLOY_DIR:-$repo/deploy}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

fail() { printf 'deploy gate FAILED: %s\n' "$*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }

command -v docker >/dev/null || fail "docker is required (the gate validates the real config)"
[ -f "$deploy/docker-compose.yml" ] || fail "no docker-compose.yml in $deploy"

# ── build a throwaway .env: the compose file refuses to interpolate without required values, and
# that refusal is itself part of what makes the stack safe.
envfile="$work/test.env"
bun run "$repo/tools/parse.ts" env-example "$deploy/.env.example" "$envfile"

compose() {
  docker compose --profile migrate --env-file "$envfile" -f "$deploy/docker-compose.yml" "$@"
}

note "interpolation + structure"
compose config -q || fail "compose config is invalid"

note "security invariants"
compose config --format json > "$work/config.json"
bun run "$repo/tools/parse.ts" security "$work/config.json" || exit 1

# 14: the release file is the list. A service whose image release.toml calls built must carry the build
# section, or compose exits 0 having built nothing and the run pulls an image that does not exist.
bun run "$repo/tools/parse.ts" built "$repo/release.toml" "$deploy/docker-compose.yml"

note "caddy validates the Caddyfile with the modules it will run"
proxy_image="cms-learn-proxy:gate"
docker build -q -t "$proxy_image" "$deploy/proxy" >/dev/null || fail "proxy image did not build"

# The build section is only worth asserting if compose acts on it: the schema image is built through the
# rendered stack, and the tag the release names must exist afterwards.
schema_ref="$(bun -e 'const t = Bun.TOML.parse(await Bun.file(process.argv.at(-1)).text()); console.log(t.images.schema.ref)' "$repo/release.toml")"
compose build schema >/dev/null || fail "compose build schema failed"
docker image inspect "${schema_ref}:test" >/dev/null 2>&1 \
  || fail "compose build schema produced no image at ${schema_ref}:test"
note "compose build schema produced ${schema_ref}:test"

# 15: a first deployment must finish its wait. The backup sidecar has no archive to report until its
# first window, so the switch waits for the services it serves and not for that one.
grep -qE 'compose up -d --wait \$wait_for' "$repo/tools/upgrade.sh" \
  || fail "the switch does not wait on the services it names"
grep -qE 'grep -vxE .backup\|schema.' "$repo/tools/upgrade.sh" \
  || fail "the wait does not exclude the backup sidecar"
if grep -qE 'up -d --wait(\s*\\|\s*\|\||\s*$)' "$repo/tools/upgrade.sh"; then
  fail "the switch still waits on every service, including one with nothing to report yet"
fi
note "the upgrade wait excludes the backup sidecar"

# The image's HEALTHCHECK is exec-form. A script without a shebang cannot be exec'd at all, so the
# service is unhealthy forever — on every deployment, with nothing to report and no way to say so.
head -1 "$deploy/backup/health.sh" | grep -q '^#!' \
  || fail "deploy/backup/health.sh has no shebang; the exec-form healthcheck fails with exec format error"
grep -q 'CMD \["/usr/local/bin/health.sh"\]' "$deploy/backup/Dockerfile" \
  || fail "the backup healthcheck no longer execs health.sh; the gate's contract moved"
note "the backup healthcheck is an executable script with a fresh-install answer"

bun run "$repo/tools/parse.ts" appsec "$deploy"

# 13: a file capability is not in the container's bounding set once every capability is dropped, and the
# kernel refuses to exec a binary carrying one outside it. The proxy's job needs no capability, so the
# binary must carry none either; a green compose cannot save a container that cannot start.
file_caps="$(docker run --rm --entrypoint /usr/sbin/getcap "$proxy_image" /usr/bin/caddy)" \
  || fail "could not read the proxy binary's file capabilities"
[ -z "$file_caps" ] \
  || fail "the proxy binary carries file capabilities ($file_caps); with cap_drop: [ALL] it cannot be executed"
note "the proxy binary carries no file capability"

docker run --rm --entrypoint caddy \
  -e DOMAIN=learn.example.com -e ACME_EMAIL=ops@example.com -e CROWDSEC_API_KEY=gate-only-key \
  -v "$deploy/Caddyfile:/etc/caddy/Caddyfile:ro" "$proxy_image" \
  validate --config /etc/caddy/Caddyfile --adapter caddyfile >/dev/null 2>"$work/caddy.err" \
  || { cat "$work/caddy.err" >&2; fail "Caddyfile is not valid"; }

note "the edge enforces a content policy, and the report path exists"
bun run "$repo/tools/parse.ts" policy "$deploy/Caddyfile" "$repo/api/src/main.cpp" "$repo/api/templates" || exit 1

note "the panel route is asserted, not merely valid"
docker run --rm --entrypoint caddy \
  -e DOMAIN=learn.example.com -e ACME_EMAIL=ops@example.com -e CROWDSEC_API_KEY=gate-only-key \
  -v "$deploy/Caddyfile:/etc/caddy/Caddyfile:ro" "$proxy_image" \
  adapt --config /etc/caddy/Caddyfile --adapter caddyfile >"$work/caddy.json" \
  || fail "Caddyfile could not be adapted"

bun run "$repo/tools/parse.ts" panel "$work/caddy.json" "$deploy/host.env.example" "$work/config.json" || exit 1

note "prometheus config parses for the pinned version"
prom_image="$(bun run "$repo/tools/parse.ts" prometheus-image "$work/config.json")"
docker run --rm -v "$deploy/prometheus/prometheus.yml:/etc/prometheus/prometheus.yml:ro" \
  --entrypoint promtool "$prom_image" check config /etc/prometheus/prometheus.yml >/dev/null \
  || fail "prometheus config is invalid"

# ── 11. the object store has a credential, and no tracked file carries one ──────────────────────
# The bytes of a task live in the store and the network is no longer the only boundary (ADR 0023), so the
# stack must refuse to start without the credential and the tracked examples must name it empty.
for key in CMSLEARN_S3_ACCESS_KEY_ID CMSLEARN_S3_SECRET_ACCESS_KEY; do
  grep -q "^$key=$" "$deploy/.env.example" || fail "deploy/.env.example must name $key empty"
  grep -q "\${$key:?" "$deploy/docker-compose.yml" || fail "docker-compose.yml does not require $key"
done
bun run "$repo/tools/parse.ts" objects-credential "$work/config.json" || exit 1
note "the object store takes its credential from .env, and the compose requires it"

if git -C "$repo" ls-files -z | xargs -0 grep -lnE "AKIA[0-9A-Z]{16}" 2>/dev/null | grep -q .; then
  fail "a tracked file carries what looks like a store credential"
fi
note "no tracked file carries a store credential"

# ── 11b. the migrate step reads what it runs ──────────────────────────────────────────────────────
# t1's schema container mounted deploy/plan and tools but not docs/dependencies.md, so the pin the wrapper
# exists to enforce could not be read and the migrate failed inside pgschema with a path that did not exist.
bun run "$repo/tools/parse.ts" mounts "$work/config.json" "$repo" "$deploy" || exit 1

if CMSLEARN_PGSCHEMA_DOC="$work/absent-dependencies.md" bash -c '. "$1/tools/pinned-pgschema.sh"' _ "$repo" >"$work/refusal" 2>&1; then
  fail "the pin resolver accepted a tree without its pin document"
fi
grep -q "absent-dependencies.md" "$work/refusal" || fail "the pin resolver did not name the missing pin document"
note "a missing pin document is refused by name"

# ── 11c. the migrate applies desired state, for the owner the deployment uses ─────────────────────
# A pre-generated plan JSON is bound to the database it was rendered from and refuses every other one, so
# the migrate cannot upgrade an existing database; and a plan rendered as postgres stamps FOR ROLE postgres,
# which a fresh deployment (whose database is owned by POSTGRES_USER) fails on. Both are asserted here.
grep -qE 'pgschema_bin" apply --file .*0001_init\.sql' "$repo/tools/apply-plan.sh" \
  || fail "the migrate does not apply the desired state (apply-plan.sh must run pgschema apply --file 0001_init.sql)"
if grep -qE 'pgschema_bin" apply --plan' "$repo/tools/apply-plan.sh"; then
  fail "the migrate applies a pre-generated plan; a fingerprint-bound plan cannot upgrade another database"
fi
owner="$(sed -n 's/^POSTGRES_USER=//p' "$deploy/.env.example" | head -1)"
[ -n "$owner" ] || fail "deploy/.env.example names no POSTGRES_USER"
foreign="$(grep -oE 'FOR ROLE [a-z_]+' "$deploy/plan/0001_init.sql" | sed 's/FOR ROLE //' | sort -u | grep -vx "$owner" || true)"
[ -z "$foreign" ] \
  || fail "the plan is rendered for a foreign owner (${foreign//$'\n'/, }); the deployment owns its database as $owner"
grep -q 'POSTGRES_USER' "$repo/tools/check-schema.sh" \
  || fail "check:schema does not build its database as the deployment owner"
note "the migrate applies desired state, and the plan and the gate both use $owner"

# ── 12. every service has its own role, and the separation is attempted rather than declared ──────
# ADR 0058: the grants were written but nothing enforced them, because every service connected as the same user. These
# attempts use each service's own credentials, and every line names the role that made it, so a refusal for the web cannot
# be mistaken for a refusal from a superuser.
bun run "$repo/tools/parse.ts" roles "$work/config.json" "$deploy/host.env.example" || exit 1

# ── 12b. the health signal and the drill use the database the deployment uses ────────────────────────
# A server that accepts connections is not a database the schema can use: pg_isready passed on a clean
# volume whose application database the init never created, and the migrate then failed on a stack the
# health check called ready.
bun run "$repo/tools/parse.ts" health "$work/config.json" "$deploy/.env.example" || exit 1
grep -q '/run/secrets/owner_db_password' "$repo/deploy/backup/restore-drill.sh" \
  || fail "the restore drill does not install the owner credential file; the documented command cannot authenticate"
grep -q 'PGPASSFILE' "$repo/deploy/backup/restore-drill.sh" \
  || fail "the restore drill does not name the password file its client reads"
note "the restore drill installs the owner credential file itself"

bun run "$repo/tools/parse.ts" backup-mounts "$work/config.json" || exit 1

# ── 12c. a restore brings the platform back, not just the rows ──────────────────────────────────────
# On a destroyed volume the dump's CREATE POLICY and GRANT statements name roles that no longer exist,
# and a --no-privileges restore leaves the api unable to read what it restored. The drill must recreate
# the roles before it restores, keep the dump's privileges, and prove the api role can read.
restore_shape() {
  local file="$1" roles_line restore_line
  grep -q -- '--no-privileges' "$repo/deploy/backup/run.sh" && { echo "the dump drops privileges"; return 1; }
  grep -q 'roles.sql' "$file" || { echo "the drill does not recreate the roles"; return 1; }
  roles_line="$(grep -n 'ensure_roles ||' "$file" | head -1 | cut -d: -f1)"
  restore_line="$(grep -n 'pg_restore' "$file" | head -1 | cut -d: -f1)"
  [ -n "$roles_line" ] && [ -n "$restore_line" ] && [ "$roles_line" -lt "$restore_line" ] \
    || { echo "the roles are not recreated before the restore"; return 1; }
  grep -q -- '--no-privileges' "$file" && { echo "the restore drops privileges"; return 1; }
  grep -q 'SET ROLE cmslearn_api_user' "$file" || { echo "the drill does not prove the api role can read"; return 1; }
  return 0
}
restore_shape "$deploy/backup/restore-drill.sh" \
  || fail "the restore drill does not bring the platform back: $(restore_shape "$deploy/backup/restore-drill.sh")"
# The case: the same check must reject the shape t3 met, a restore that leaves the platform unable to serve.
sed 's/SET ROLE cmslearn_api_user/SET ROLE nobody_reads_this/' "$deploy/backup/restore-drill.sh" >"$work/drill-broken.sh"
if restore_shape "$work/drill-broken.sh"; then
  fail "the gate accepted a restore that leaves the platform unable to serve"
fi
note "the drill recreates the roles before the restore, restores the privileges, and proves the api role reads"

attempt() {  # role, password, SQL: prints the role beside the outcome, then the outcome alone
  local role="$1" password="$2" sql="$3" outcome
  if PGPASSWORD="$password" PGHOST="$cluster" PGPORT="$port" PGDATABASE=cmslearn_roles PGUSER="$role"             psql -X -q -tA -c "$sql" >/dev/null 2>"$work/attempt.err"; then
    outcome="allowed"
  else
    outcome="refused: $(head -1 "$work/attempt.err" | sed 's/^ERROR:  //')"
  fi
  printf '  %-22s %s\n' "$role" "$outcome" >&2
  printf '%s' "$outcome"
}

expect_refused() {
  local got
  got="$(attempt "$1" "$2" "$3")"
  case "$got" in
    refused:*) note "$1 is refused $4" ;;
    *) fail "$1 was allowed $4 — a service's role reaches what it does not need" ;;
  esac
}

expect_allowed() {
  local got
  got="$(attempt "$1" "$2" "$3")"
  [ "$got" = "allowed" ] || fail "$1 cannot $4, which its job needs ($got)"
  note "$1 may $4"
}

CERTIFICATE_INSERT="INSERT INTO generation_certificates (job_id, task_id, task_version, outcome, checks, commit_id, evidence) VALUES (NULL, 'gate', 1, 'verified', '[\"the deploy gate wrote this\"]'::jsonb, repeat('a', 40), '{}'::jsonb)"

note "the first-run target exists and does what it claims"
makefile="${FIRST_RUN_MAKEFILE:-$repo/Makefile}"
[ -f "$makefile" ] || fail "no Makefile at $makefile"
grep -qE '^first-run:' "$makefile" || fail "the Makefile declares no first-run target"
grep -qE '^[[:space:]]+bash tools/first-run\.sh$' "$makefile" || fail "the first-run target does not run tools/first-run.sh"
[ -f "$repo/tools/first-run.sh" ] || fail "no tools/first-run.sh"
bash "$repo/tools/check-first-run.sh" || fail "the first-run target does not do what it claims"

if command -v initdb >/dev/null 2>&1 && command -v psql >/dev/null 2>&1; then
  . "$repo/tools/postgres-cluster.sh"
  pg_cluster_binaries
  cluster="$(mktemp -d)"
  port=$((56400 + (RANDOM % 200)))
  pg_cluster_prepare "$cluster" >/dev/null 2>&1
  pg_cluster_init "$cluster" >"$cluster/initdb.log" 2>&1 || fail "the scratch cluster would not start"
  pg_cluster_start "$cluster" "$port" "$cluster/pg.log" >/dev/null 2>&1 || fail "the scratch cluster would not start"
  trap 'pg_cluster_stop "$cluster" >/dev/null 2>&1 || true; rm -rf "$cluster"' EXIT

  psql -X -h "$cluster" -p "$port" -U postgres -q -c "CREATE DATABASE cmslearn_roles" >/dev/null 2>&1
  # The plan stamps the deployment owner, so the cluster must hold that role, exactly as the deployment's
  # database does; applying as postgres here would hide a plan the deployment cannot use.
  owner="$(sed -n 's/^POSTGRES_USER=//p' "$deploy/.env.example" | head -1)"
  psql -X -h "$cluster" -p "$port" -U postgres -q -c "CREATE ROLE \"$owner\" LOGIN SUPERUSER PASSWORD 'gate-owner'" >/dev/null 2>&1     || fail "could not create the deployment owner $owner"
  psql -X -h "$cluster" -p "$port" -U postgres -d cmslearn_roles -q -v ON_ERROR_STOP=1     -v api_password=gate_api -v generator_password=gate_generator -v certifier_password=gate_certifier     -v judge_password=gate_judge -v bank_password=gate_bank -v backup_password=gate_backup     -f "$deploy/roles.sql" >/dev/null 2>&1 || fail "deploy/roles.sql does not apply"
  PGHOST="$cluster" PGPORT="$port" PGDATABASE=cmslearn_roles PGUSER="$owner"     bash "$repo/tools/apply-plan.sh" >/dev/null 2>&1 || fail "the plan does not apply to the roles database"

  # A certificate names a task, so the attempts below need one row to point at; it is written as the owner, because the
  # point of these attempts is what the service roles may do afterwards, not how the row got there.
  psql -X -h "$cluster" -p "$port" -U postgres -d cmslearn_roles -q >/dev/null 2>&1 <<'SQL'
SELECT set_config('cms.actor_id', 'a0000001-1111-4111-8111-0000000000d1', true);
SELECT set_config('cms.actor_kind', 'admin', true);
SELECT set_config('cms.invoked_by', 'check-deploy', true);
INSERT INTO admin_accounts (id, handle, status) VALUES ('a0000001-1111-4111-8111-0000000000d1', 'gate', 'active')
  ON CONFLICT DO NOTHING;
INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb, checker,
                   origin, verification, solution, content_hash)
VALUES ('gate-task', 1, 'draft', 'Gate', 'ประตู', 900, 1000, 256, 512, 'token', 'original', 'pending', '', repeat('f', 64))
  ON CONFLICT DO NOTHING;
SQL

  expect_allowed cmslearn_certifier_user gate_certifier "${CERTIFICATE_INSERT/gate/gate-task}" "write a certificate"
  expect_refused cmslearn_certifier_user gate_certifier     "INSERT INTO generation_jobs (task_id, task_version) VALUES ('gate-task', 1)" "a generation job"
  expect_refused cmslearn_certifier_user gate_certifier     "UPDATE tasks SET title_en = 'hijacked' WHERE id = 'gate-task'" "any column of a task but its verification"
  expect_refused cmslearn_generator_user gate_generator "$CERTIFICATE_INSERT" "a certificate"
  expect_refused cmslearn_judge_user gate_judge "SELECT * FROM learner_accounts" "the bank"
  expect_refused cmslearn_api_user gate_api "$CERTIFICATE_INSERT" "a certificate"
  note "each line above names the role that attempted it, so no refusal came from a superuser"
else
  note "skipped: no PostgreSQL binaries, so the service roles were not attempted"
fi

printf 'deploy gate: OK\n'
