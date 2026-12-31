#!/usr/bin/env bash
# The generation pipeline's gate.
#
# ADR 0028 says no vendor, endpoint, model id, region or key of ours enters the product; ADR 0015 says the worker
# records what each step produced. This gate asserts both from the outside: it greps the active services for a
# vendor, it proves the generator role cannot rewrite its append-only evidence, and it proves the worker refuses
# to start without the deployer's configuration.
#
# Needs PostgreSQL server binaries for the role half; without them that half is reported as not run, not passed.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

fail() { printf 'pipeline gate FAILED: %s\n' "$*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

work="$(mktemp -d)"

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

worker="${CMS_GENERATE_BINARY:-$repo/build/safety/generator/cms_generate}"
[ -x "$worker" ] || fail "no generator worker at $worker; build it with: cmake --build --preset safety"

# ── 1. no vendor of ours ────────────────────────────────────────────────────────────────────────
# A default endpoint, model name or region compiled in is the mistake ADR 0028 exists to prevent. The patterns are
# vendor names and key shapes, never a value of a deployer's. The falsifiers are the one place allowed to name a
# vendor, because naming one is how they prove this gate bites.
vendors='api\.openai\.com|openai\.azure\.com|anthropic\.com|generativelanguage\.googleapis\.com|bedrock-runtime|dashscope|api\.mistral\.ai|api\.groq\.com|openrouter\.ai|api\.together\.(ai|xyz)|fireworks\.ai|sk-[A-Za-z0-9]{16,}|AKIA[0-9A-Z]{16}'
hits="$(grep -rlnE "$vendors" \
  "$repo/services/gateway" "$repo/services/bank" "$repo/core" "$repo/generator" \
  "$repo/deploy" "$repo/tools" \
  --include='*.cpp' --include='*.hpp' --include='*.ts' --include='*.sh' --include='*.yml' \
  --include='*.json' --include='*.example' 2>/dev/null \
  | grep -v "^$repo/tools/check-pipeline.sh$" \
  | grep -v "^$repo/tools/falsify/cases/" || true)"
[ -z "$hits" ] || fail "a vendor of ours appears in the tree: $(printf '%s' "$hits" | tr '\n' ' ')"
note "no model vendor, endpoint or key of ours anywhere in the tree"

# ── 2. the boundary: the gateway and bank cannot hold a model key ───────────────────────────────
for service_dir in "$repo/services/gateway" "$repo/services/bank"; do
  if grep -rln "cms/generate/" "$service_dir" --include='*.cpp' --include='*.hpp' 2>/dev/null | grep -q .; then
    fail "the $(basename "$service_dir") service includes the generation client; it must never hold a model key (ADR 0028)"
  fi
done
note "the gateway and bank services do not include the generation client"

# ── 3. the worker refuses to start without the deployer's configuration ────────────────────────
set +e
refusal="$(env -i "$worker" --check 2>&1)"
status=$?
set -e
[ "$status" -eq 2 ] || fail "the worker started without configuration (exit $status)"
# The model is the operator's record, so its keys are not compiled in: the refusal names every required key, now in
# the unified CMS_* names of ADR 0091.
required_keys=(
  DATABASE_URL
  CMS_S3_ENDPOINT
  CMS_S3_REGION
  CMS_S3_BUCKET
  AWS_ACCESS_KEY_ID
  AWS_SECRET_ACCESS_KEY
  CMS_CONTENT_ROOT
  CMS_GENERATOR_COMMIT
  CMS_NATS_URL
  CMS_GENERATOR_SEAL_KEY_FILE
)
for key in "${required_keys[@]}"; do
  printf '%s' "$refusal" | grep -q "$key" || fail "the refusal does not name $key: $refusal"
done
printf '%s' "$refusal" | grep -q '=' && fail "the refusal printed a value"
note "the worker refuses to start and names every missing key, printing no value"

# A partially configured worker refuses the one key it lacks and prints none of the values it was given.
sentinel="sentinel-value-that-must-not-be-printed"
set +e
partial="$(env -i \
  CMS_SERVICE=generator \
  DATABASE_URL="postgres://$sentinel" \
  CMS_S3_ENDPOINT="https://$sentinel.invalid" \
  CMS_S3_REGION="$sentinel" \
  CMS_S3_BUCKET="$sentinel" \
  AWS_ACCESS_KEY_ID="$sentinel" \
  AWS_SECRET_ACCESS_KEY="$sentinel" \
  CMS_CONTENT_ROOT="/$sentinel" \
  CMS_GENERATOR_COMMIT="$sentinel" \
  CMS_NATS_URL="nats://$sentinel" \
  "$worker" --check 2>&1)"
partial_status=$?
set -e
[ "$partial_status" -eq 2 ] || fail "the worker accepted a configuration missing CMS_GENERATOR_SEAL_KEY_FILE (exit $partial_status)"
printf '%s' "$partial" | grep -q "CMS_GENERATOR_SEAL_KEY_FILE" || fail "the partial refusal does not name CMS_GENERATOR_SEAL_KEY_FILE: $partial"
if printf '%s' "$partial" | grep -q "$sentinel"; then
  fail "the refusal printed a configuration value"
fi
note "a partial configuration is refused naming the missing key, without printing any supplied value"

# ── 4. the generator role's privilege boundary in its own schema ───────────────────────────────
port=$((64800 + (RANDOM % 80)))
pg_cluster_binaries
for tool in initdb pg_ctl psql createdb; do
  command -v "$tool" >/dev/null 2>&1 || {
    note "the role half did not run: PostgreSQL binaries are not installed ($tool is missing)"
    fail "the role half of the pipeline gate did not run; a gate that passes without it proves nothing"
  }
done
pg_cluster_prepare "$work" || fail "the cluster cannot be handed to the postgres user"
pg_cluster_init "$work" >/dev/null 2>&1 || fail "initdb failed"
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || fail "the scratch cluster did not start"
roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null 2>&1 \
  || fail "deploy/postgres/roles.sql failed"
rm -f "$roles_script"

for migration in "$repo"/services/generator/migrations/*.sql; do
  awk '/^-- migrate:up/{flag=1;next}/^-- migrate:down/{flag=0}flag' "$migration" >"$work/up.sql"
  psql -X -h "$work" -p "$port" -U postgres -d cms_generator -q -v ON_ERROR_STOP=1 -f "$work/up.sql" \
    >/dev/null 2>&1 || fail "migration $(basename "$migration") did not apply"
done

grep -q "GRANT SELECT, INSERT ON generation_artefacts TO cms_generator_app" \
  "$repo/services/generator/migrations/0001_init.sql" \
  || fail "the migration does not grant cms_generator_app SELECT and INSERT on generation_artefacts"
if grep -qE "GRANT [^;]*UPDATE[^;]* ON generation_artefacts TO cms_generator_app" \
    "$repo/services/generator/migrations/"*.sql; then
  fail "the migration grants the generator role UPDATE on generation_artefacts; the evidence is append-only"
fi
grep -q "GRANT SELECT, INSERT, UPDATE ON generation_jobs TO cms_generator_app" \
  "$repo/services/generator/migrations/0001_init.sql" \
  || fail "the migration does not grant cms_generator_app UPDATE on generation_jobs"
if grep -qE "GRANT [^;]*DELETE[^;]* ON generation_jobs TO cms_generator_app" \
    "$repo/services/generator/migrations/"*.sql; then
  fail "the migration grants the generator role DELETE on generation_jobs"
fi
if grep -qE "^ALTER DEFAULT PRIVILEGES" "$repo/services/generator/migrations/"*.sql \
    "$repo/deploy/postgres/roles.sql"; then
  fail "a blanket ALTER DEFAULT PRIVILEGES grant is configured; privileges must be explicit per table"
fi
grep -qE "CREATE ROLE cms_generator_app WITH LOGIN .*NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT" \
  "$repo/deploy/postgres/roles.sql" \
  || fail "cms_generator_app is not a least-privilege login role in deploy/postgres/roles.sql"
note "the generator migrations grant explicit append-only evidence and job-update privileges to cms_generator_app"

as_generator() {
  psql -X -h "$work" -p "$port" -U postgres -d cms_generator -tAq \
    -c "SET ROLE cms_generator_app" -c "$1" 2>&1
}

set +e
wrote="$(as_generator "INSERT INTO generation_jobs (task_id, task_version) VALUES ('probe-task', 1)" 2>&1)"
wrote_status=$?
set -e
[ "$wrote_status" -eq 0 ] || fail "the generator role cannot write its own record: $wrote"
rows="$(psql -X -h "$work" -p "$port" -U postgres -d cms_generator -tAq -c "SELECT count(*) FROM generation_jobs")"
[ "$rows" = "1" ] || fail "the generator role reported success and wrote no job row"
note "the generator role writes its own queued job record"

# The start state is a property of the table: a job is created queued, and a row that is already done or failed cannot
# be written at all — as the owner or as the role the worker runs under.
for state in done failed; do
  refusal="$(psql -X -h "$work" -p "$port" -U postgres -d cms_generator -tAq \
    -c "INSERT INTO generation_jobs (task_id, task_version, state) VALUES ('probe-task', 1, '$state')" 2>&1 || true)"
  printf '%s' "$refusal" | grep -q "is created queued, not $state" \
    || fail "an insert of a $state job as the owner was not refused: $refusal"
  refusal="$(as_generator "INSERT INTO generation_jobs (task_id, task_version, state) VALUES ('probe-task', 1, '$state')" || true)"
  printf '%s' "$refusal" | grep -q "is created queued, not $state" \
    || fail "an insert of a $state job as the generator was not refused: $refusal"
  note "an insert of a $state job is refused as the owner and as the generator, naming the start state"
done

# Evidence rows are append-only for the runtime role: one can be inserted, but not rewritten or removed.
set +e
artefact="$(as_generator "INSERT INTO generation_artefacts (job_id, step, kind, inline_text, digest, model_id, prompt_version, seed, call_index) SELECT id, 1, 'plan', 'x', repeat('a', 64), 'model', 'v1', 0, 1 FROM generation_jobs WHERE task_id = 'probe-task'" 2>&1)"
artefact_status=$?
set -e
[ "$artefact_status" -eq 0 ] || fail "the generator role cannot append an evidence row: $artefact"
refusal="$(as_generator "UPDATE generation_artefacts SET inline_text = 'changed'" || true)"
printf '%s' "$refusal" | grep -q "permission denied for table generation_artefacts" \
  || fail "the generator role rewrote its evidence: $refusal"
note "the generator role appends an artefact and cannot rewrite it: permission denied for table generation_artefacts"

refusal="$(as_generator "DELETE FROM generation_jobs WHERE task_id = 'probe-task'" || true)"
printf '%s' "$refusal" | grep -q "permission denied for table generation_jobs" \
  || fail "the generator role deleted its job: $refusal"
note "the generator role cannot delete its job: permission denied for table generation_jobs"

printf 'pipeline gate: OK\n'
