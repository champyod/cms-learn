#!/usr/bin/env bash
# The runnable half of the live E2E harness: a scratch PostgreSQL server bootstrapped exactly as the
# deployment bootstraps it (deploy/postgres/roles.sql), then every service's forward migrations applied
# by its own migrator role, then the least-privilege contract attempted with each runtime role.
#
# Two ways to run the server, chosen by what the host provides: native initdb/pg_ctl/psql (the CI
# runner), or an ephemeral `--network none` PostgreSQL container from a pinned local/mountable image
# (CMS_E2E_POSTGRES_IMAGE, default postgres:15). The container publishes no port and mounts the checkout
# read-only; it is removed in the exit trap. Neither mode touches an existing server.
#
# Exit: 0 passed, 1 a contract failed, 77 host-blocked (no PostgreSQL binaries and no container image).
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
image="${CMS_E2E_POSTGRES_IMAGE:-}"
if [ -z "$image" ] && [ -f "$repo/deploy/postgres/Dockerfile" ]; then
  image="$(grep -oE 'postgres:[0-9.]+@sha256:[0-9a-f]{64}' "$repo/deploy/postgres/Dockerfile" | head -1)"
fi
if [ -n "$image" ] && ! printf '%s' "$image" | grep -qE '@sha256:[0-9a-f]{64}$'; then
  echo "e2e pg FAILED: CMS_E2E_POSTGRES_IMAGE=$image is not digest-pinned; set a postgres:<ver>@sha256:<64 hex> reference" >&2
  exit 1
fi

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"
# shellcheck source=tools/bench/e2e/lib.sh
. "$repo/tools/bench/e2e/lib.sh"
pg_cluster_binaries

mode="blocked"
if command -v initdb >/dev/null 2>&1 && command -v pg_ctl >/dev/null 2>&1 && command -v psql >/dev/null 2>&1; then
  mode="native"
elif [ "${CMS_E2E_PG_MODE:-auto}" = "docker" ] && command -v docker >/dev/null 2>&1; then
  if [ -n "$image" ] && e2e_image_ready "$image"; then
    mode="docker"
  fi
elif [ "${CMS_E2E_PG_MODE:-auto}" = "auto" ] && command -v docker >/dev/null 2>&1 && [ -n "$image" ] && e2e_image_ready "$image"; then
  mode="docker"
fi
if [ "$mode" = "blocked" ]; then
  echo "BLOCKED  PostgreSQL 6-database - no PostgreSQL server binaries (initdb, pg_ctl, psql) on PATH and no digest-pinned PostgreSQL 15+ container image available (set CMS_E2E_POSTGRES_IMAGE=postgres:<ver>@sha256:<64 hex> or provide the base image in deploy/postgres/Dockerfile); the six-database proof did not run"
  exit 77
fi

work="$(mktemp -d "${TMPDIR:-/tmp}/cms-e2e-pg-XXXXXX")"
container="cms-e2e-pg-$$-$RANDOM"
port=$((57200 + (RANDOM % 300)))
host=""

cleanup() {
  if [ "$mode" = "native" ]; then
    pg_cluster_stop "$work" >/dev/null 2>&1 || true
  else
    docker rm -f "$container" >/dev/null 2>&1 || true
  fi
  rm -rf "$work"
}
trap cleanup EXIT

rand_pw() { od -An -tx1 -N16 /dev/urandom | tr -d ' \n'; }

if [ "$mode" = "native" ]; then
  pg_cluster_prepare "$work" >/dev/null || { echo "e2e pg FAILED: the scratch directory cannot be handed to the postgres user" >&2; exit 1; }
  pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "e2e pg FAILED: initdb failed: $(tail -1 "$work/initdb.log")" >&2; exit 1; }
  pg_cluster_start "$work" "$port" "$work/pg.log" || { echo "e2e pg FAILED: pg_ctl start failed: $(tail -1 "$work/pg.log")" >&2; exit 1; }
  host="$work"
  roles_path="$repo/deploy/postgres/roles.sql"
else
  postgres_pw="$(rand_pw)"
  docker run -d --rm --name "$container" --network none \
    -e POSTGRES_USER=postgres -e POSTGRES_PASSWORD="$postgres_pw" \
    -v "$repo:/src:ro" "$image" >/dev/null || { echo "e2e pg FAILED: could not start the scratch PostgreSQL container" >&2; exit 1; }
  ready=0
  for _ in $(seq 1 60); do
    if docker exec "$container" pg_isready -h 127.0.0.1 -U postgres >/dev/null 2>&1; then ready=1; break; fi
    sleep 0.5
  done
  [ "$ready" -eq 1 ] || { echo "e2e pg FAILED: the scratch PostgreSQL container did not become ready" >&2; exit 1; }
  host="127.0.0.1"
  roles_path="/src/deploy/postgres/roles.sql"
fi

psql_as() {  # user db password: SQL on stdin, quiet, stop on first error
  local user="$1" db="$2" password="$3"
  if [ "$mode" = "docker" ]; then
    PGPASSWORD="$password" docker exec -i -e PGPASSWORD "$container" \
      psql -X -h 127.0.0.1 -U "$user" -d "$db" -v ON_ERROR_STOP=1 -q -A -t
  else
    PGPASSWORD="$password" psql -X -h "$host" -p "$port" -U "$user" -d "$db" -v ON_ERROR_STOP=1 -q -A -t
  fi
}

declare -A pw
for key in auth control bank classroom submission generator; do
  pw["${key}_migrator"]="$(rand_pw)"
  pw["${key}_app"]="$(rand_pw)"
done
pw["control_audit_writer"]="$(rand_pw)"
pw["postgres"]="${postgres_pw:-gate-only-postgres}"

umask 077
roles_file="$work/roles.sql"
chmod 600 "$roles_file" 2>/dev/null || true
{
  printf "\\set ON_ERROR_STOP on\n"
  printf "\\set auth_migrator_password '%s'\n" "${pw[auth_migrator]}"
  printf "\\set auth_app_password '%s'\n" "${pw[auth_app]}"
  printf "\\set control_migrator_password '%s'\n" "${pw[control_migrator]}"
  printf "\\set control_app_password '%s'\n" "${pw[control_app]}"
  printf "\\set control_audit_writer_password '%s'\n" "${pw[control_audit_writer]}"
  printf "\\set bank_migrator_password '%s'\n" "${pw[bank_migrator]}"
  printf "\\set bank_app_password '%s'\n" "${pw[bank_app]}"
  printf "\\set classroom_migrator_password '%s'\n" "${pw[classroom_migrator]}"
  printf "\\set classroom_app_password '%s'\n" "${pw[classroom_app]}"
  printf "\\set submission_migrator_password '%s'\n" "${pw[submission_migrator]}"
  printf "\\set submission_app_password '%s'\n" "${pw[submission_app]}"
  printf "\\set generator_migrator_password '%s'\n" "${pw[generator_migrator]}"
  printf "\\set generator_app_password '%s'\n" "${pw[generator_app]}"
  printf "\\i '%s'\n" "$roles_path"
} >"$roles_file"
chmod 400 "$roles_file"

if [ "$mode" = "docker" ]; then
  docker exec -i "$container" psql -X -h 127.0.0.1 -U postgres -d postgres -v ON_ERROR_STOP=1 -q <"$roles_file" >"$work/roles.log" 2>&1
else
  psql_as postgres postgres "${pw[postgres]}" <"$roles_file" >"$work/roles.log" 2>&1
fi
status=$?
rm -f "$roles_file"
[ "$status" -eq 0 ] || { echo "e2e pg FAILED: deploy/postgres/roles.sql did not apply: $(tail -3 "$work/roles.log" | tr '\n' ' ')" >&2; exit 1; }
echo "  [ok] deploy/postgres/roles.sql applied to a scratch cluster (${mode} mode)"

services=(auth control bank classroom submission generator)
databases=(cms_auth cms_control cms_bank cms_classroom cms_submission cms_generator)
limits=(20 10 20 15 25 8)
timeouts=(5s 10s 10s 15s 10s 30s)
fail=0
pass=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s - %s\n' "$1" "$2"; fail=$((fail + 1)); }

role_query="SELECT rolname || '|' || rolconnlimit FROM pg_roles WHERE rolname ~ '^cms_(auth|control|bank|classroom|submission|generator)_(app|migrator)\$' OR rolname = 'cms_control_audit_writer' ORDER BY 1;"
role_lines="$(printf '%s\n' "$role_query" | psql_as postgres postgres "${pw[postgres]}")" \
  || { echo "e2e pg FAILED: could not list roles" >&2; exit 1; }
expected_roles="$(for index in "${!services[@]}"; do
  svc="${services[$index]}"
  printf 'cms_%s_migrator|2\n' "$svc"
  printf 'cms_%s_app|%s\n' "$svc" "${limits[$index]}"
done
printf 'cms_control_audit_writer|4\n')"
expected_roles="$(printf '%s\n' "$expected_roles" | sort -u)"
actual_roles="$(printf '%s\n' "$role_lines" | sort -u)"
if [ "$actual_roles" = "$expected_roles" ]; then
  ok "13 roles exist with the spec connection limits (6 migrators, 6 app roles, audit writer); gateway and judge hold none"
else
  bad "the role table matches the spec" "expected $(printf '%s' "$expected_roles" | tr '\n' ' '); got $(printf '%s' "$actual_roles" | tr '\n' ' ')"
fi

template_query="SELECT rolname || '|' || CASE WHEN rolcanlogin THEN 'login' ELSE 'nologin' END FROM pg_roles WHERE rolname LIKE 'cmslearn_%' ORDER BY 1;"
template_lines="$(printf '%s\n' "$template_query" | psql_as postgres postgres "${pw[postgres]}")" \
  || { echo "e2e pg FAILED: could not list template roles" >&2; exit 1; }
expected_templates="$(printf '%s\n' \
  'cmslearn_app|nologin' \
  'cmslearn_backup|nologin' \
  'cmslearn_certifier|nologin' \
  'cmslearn_generator|nologin' \
  'cmslearn_judge|nologin' \
  'cmslearn_migrate|nologin' | sort -u)"
actual_templates="$(printf '%s\n' "$template_lines" | sort -u)"
if [ "$actual_templates" = "$expected_templates" ]; then
  ok "six cmslearn_* template roles exist NOLOGIN (no login credential)"
else
  bad "the template role table matches the spec" "expected $(printf '%s' "$expected_templates" | tr '\n' ' '); got $(printf '%s' "$actual_templates" | tr '\n' ' ')"
fi

extract_up() { awk '/^-- migrate:up/{flag=1;next}/^-- migrate:down/{flag=0}flag' "$1"; }
extract_down() { awk '/^-- migrate:down/{flag=1;next}/^-- migrate:up/{flag=0}flag' "$1"; }
schema_fingerprint() {  # db, role, password -> md5 of ordered schema objects (columns, constraints, indexes, functions, triggers)
  local db="$1" role="$2" password="$3"
  printf '%s\n' "SELECT coalesce(md5(string_agg(entry, ',' ORDER BY entry)), 'empty') FROM (
  SELECT 'column:' || n.nspname || '.' || c.relname || '.' || a.attname AS entry
    FROM pg_attribute a
    JOIN pg_class c ON c.oid = a.attrelid
    JOIN pg_namespace n ON n.oid = c.relnamespace
   WHERE a.attnum > 0 AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'v', 'm', 'f')
     AND n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema'
  UNION ALL
  SELECT 'constraint:' || n.nspname || '.' || c.conname || ':' || pg_get_constraintdef(c.oid)
    FROM pg_constraint c
    JOIN pg_namespace n ON n.oid = c.connamespace
   WHERE n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema'
  UNION ALL
  SELECT 'index:' || n.nspname || '.' || i.relname || ':' || pg_get_indexdef(i.oid)
    FROM pg_class i
    JOIN pg_namespace n ON n.oid = i.relnamespace
   WHERE i.relkind = 'i' AND n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema'
  UNION ALL
  SELECT 'function:' || n.nspname || '.' || p.proname || '(' || pg_get_function_identity_arguments(p.oid) || '):' || pg_get_functiondef(p.oid)
    FROM pg_proc p
    JOIN pg_namespace n ON n.oid = p.pronamespace
   WHERE p.prokind IN ('f', 'p') AND n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema'
  UNION ALL
  SELECT 'trigger:' || n.nspname || '.' || c.relname || '.' || t.tgname || ':' || pg_get_triggerdef(t.oid)
    FROM pg_trigger t
    JOIN pg_class c ON c.oid = t.tgrelid
    JOIN pg_namespace n ON n.oid = c.relnamespace
   WHERE NOT t.tgisinternal AND n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema'
) AS entries;" \
    | psql_as "$role" "$db" "$password" 2>/dev/null
}

for index in "${!services[@]}"; do
  svc="${services[$index]}"
  db="${databases[$index]}"
  migrator="cms_${svc}_migrator"
  app="cms_${svc}_app"
  mig_pw="${pw[${svc}_migrator]}"
  latest=""
  while IFS= read -r file; do
    up="$work/${svc}_$(basename "$file")"
    extract_up "$file" >"$up"
    if ! psql_as "$migrator" "$db" "$mig_pw" <"$up" >"$work/migrate.log" 2>&1; then
      bad "$db $(basename "$file") applies as $migrator" "$(tail -2 "$work/migrate.log" | tr '\n' ' ')"
      continue
    fi
    latest="$file"
  done < <(find "$repo/services/$svc/migrations" -maxdepth 1 -name '*.sql' | sort)
  if [ -n "$latest" ]; then
    name="$(basename "$latest")"
    before="$(schema_fingerprint "$db" "$migrator" "$mig_pw")"
    extract_down "$latest" >"$work/${svc}_down.sql"
    if ! psql_as "$migrator" "$db" "$mig_pw" <"$work/${svc}_down.sql" >"$work/down.log" 2>&1; then
      bad "$db rollback of $name" "down migration failed: $(tail -2 "$work/down.log" | tr '\n' ' ')"
    else
      after_down="$(schema_fingerprint "$db" "$migrator" "$mig_pw")"
      if ! psql_as "$migrator" "$db" "$mig_pw" <"$work/${svc}_${name}" >"$work/reup.log" 2>&1; then
        bad "$db rollback of $name" "up migration did not re-apply after rollback: $(tail -2 "$work/reup.log" | tr '\n' ' ')"
      else
        after_up="$(schema_fingerprint "$db" "$migrator" "$mig_pw")"
        if [ "$after_down" = "$before" ]; then
          bad "$db rollback of $name" "down migration changed nothing in the database schema"
        elif [ "$after_up" != "$before" ]; then
          bad "$db rollback of $name" "re-applying the migration produced a different schema"
        else
          ok "$db rollback of $name changed the schema and re-applying restored it"
        fi
      fi
    fi
  fi
  tables="$(printf "SELECT count(*) FROM information_schema.tables WHERE table_schema='public';" | psql_as "$app" "$db" "${pw[${svc}_app]}" 2>/dev/null)"
  if [ -n "$tables" ] && [ "$tables" -gt 0 ]; then ok "$db migrations applied; $app reads $tables public table(s)"; else bad "$db migrations applied" "the app role sees ${tables:-no} table(s)"; fi
  if printf "CREATE TABLE should_not_exist (id int);" | psql_as "$app" "$db" "${pw[${svc}_app]}" >"$work/err.log" 2>&1; then
    bad "$app cannot create tables" "CREATE TABLE succeeded"
  else
    ok "$app cannot create tables (DDL denied)"
  fi
  printf "CREATE TABLE IF NOT EXISTS schema_migrations (version text PRIMARY KEY);" | psql_as "$migrator" "$db" "${pw[${svc}_migrator]}" >/dev/null 2>&1
  if printf "INSERT INTO schema_migrations (version) VALUES ('e2e-should-fail');" | psql_as "$app" "$db" "${pw[${svc}_app]}" >"$work/err.log" 2>&1; then
    bad "$app cannot write schema_migrations" "INSERT succeeded"
  else
    ok "$app cannot write schema_migrations"
  fi
  other_index=$(( (index + 1) % ${#services[@]} ))
  other_db="${databases[$other_index]}"
  if printf "SELECT 1;" | psql_as "$app" "$other_db" "${pw[${svc}_app]}" >"$work/err.log" 2>&1; then
    bad "$app refused ${other_db}" "CONNECT succeeded across service databases"
  else
    ok "$app is refused ${other_db}"
  fi
  got_timeout="$(printf "SHOW statement_timeout;" | psql_as "$app" "$db" "${pw[${svc}_app]}" 2>/dev/null)"
  if [ "$got_timeout" = "${timeouts[$index]}" ]; then ok "$app statement_timeout is $got_timeout"; else bad "$app statement_timeout" "expected ${timeouts[$index]}, got ${got_timeout:-none}"; fi
done

# Concurrent migration: roll the newest submission migration back, then race two migrators applying it
# inside their own transactions. At least one must win and the final schema must equal the migrated one:
# a losing migrator rolls back cleanly instead of leaving half-applied schema.
conc_file="$repo/services/submission/migrations/0002_grading_inputs.sql"
conc_mig="cms_submission_migrator"
conc_pw="${pw[submission_migrator]}"
conc_before="$(schema_fingerprint cms_submission "$conc_mig" "$conc_pw")"
extract_down "$conc_file" | psql_as "$conc_mig" cms_submission "$conc_pw" >"$work/conc-down.log" 2>&1
extract_up "$conc_file" >"$work/conc-up.sql"
for slot in 1 2; do
  (
    { printf 'BEGIN;\n'; cat "$work/conc-up.sql"; printf '\nCOMMIT;\n'; } \
      | psql_as "$conc_mig" cms_submission "$conc_pw" >"$work/conc.$slot.log" 2>&1
    printf '%s' "$?" >"$work/conc.$slot.rc"
  ) &
done
wait
conc_ok=0
for slot in 1 2; do
  [ "$(cat "$work/conc.$slot.rc" 2>/dev/null)" = "0" ] && conc_ok=$((conc_ok + 1))
done
conc_after="$(schema_fingerprint cms_submission "$conc_mig" "$conc_pw")"
if [ "$conc_ok" -ge 1 ] && [ "$conc_after" = "$conc_before" ]; then
  ok "concurrent migration of submission/0002: $conc_ok applied, $((2 - conc_ok)) rolled back cleanly, schema consistent"
else
  bad "concurrent migration of submission/0002" "$conc_ok of 2 applied; schema $( [ "$conc_after" = "$conc_before" ] && echo consistent || echo differs ): $(tail -1 "$work/conc.1.log" | tr '\n' ' ')"
fi

if printf "SELECT count(*) FROM audit.audit_log;" | psql_as cms_control_audit_writer cms_control "${pw[control_audit_writer]}" >/dev/null 2>&1 \
  && ! printf "CREATE TABLE audit.should_not_exist (id int);" | psql_as cms_control_audit_writer cms_control "${pw[control_audit_writer]}" >/dev/null 2>&1; then
  ok "cms_control_audit_writer reads audit.audit_log and cannot create tables"
else
  bad "cms_control_audit_writer contract" "the audit writer could not read audit.audit_log or created a table"
fi

printf '\ne2e pg: %s assertion(s) behaved, %s failed (%s mode)\n' "$pass" "$fail" "$mode"
[ "$fail" -eq 0 ]
