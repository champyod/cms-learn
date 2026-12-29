#!/usr/bin/env bash
# The task-visibility gate: the audience ranges the schema enforces, and the real serving query.
#
# The encoded audience values come from cms_principal_value, the one module allowed to compute 2^48, so
# this gate never writes one by hand. The serving half rebuilds cms_serve_tests from this tree's
# services/bank/legacy/src/next_task.cpp and runs its live-database cases against the real plan: a task with no
# visibility row is hidden, and a task granted to everyone is served. The rebuild is what lets the
# falsification case plant a defect in the predicate and see this gate go red (about ten seconds).
#
# Skips (exit 77) when the PostgreSQL server binaries or the C++ build are not installed.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
seeder="${1:-$repo/build/safety/services/bank/cms_seed_content}"
principal_value="${2:-$repo/build/safety/services/bank/cms_principal_value}"
build="${3:-$repo/build/safety}"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql ar; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done

# The compiler is asked for, not assumed: the pinned image keeps GCC 16 under /usr/local/bin while a host layout keeps it
# under /usr/bin, and a gate that only works where its author's PATH happened to be fails the next reader for the wrong
# reason. CXX wins when it is set, because that is the variable a toolchain answers with.
compiler="${CXX:-}"
if [ -z "$compiler" ]; then
  compiler="$(command -v g++ || true)"
fi
if [ -z "$compiler" ] || [ ! -x "$compiler" ]; then
  refuse "no C++ compiler is available — install g++ (or point CXX at one); this tree's services/bank/legacy/src/next_task.cpp is recompiled by this gate"
fi
for binary in "$seeder" "$principal_value"; do
  [ -x "$binary" ] \
    || refuse "no executable at $binary — build it with: cmake --preset safety && cmake --build --preset safety --target cms_seed_content cms_principal_value"
done

refuse() { printf 'visibility gate REFUSED: %s\n' "$*" >&2; exit 2; }

# The serving half relinks this tree's own bank objects, so a cms_serve_tests copied from another machine
# cannot stand in for them: the artefacts below are the build this gate reads, and they are declared as the
# runner's needs too, so a machine without them refuses before any case runs.
flags_make="$build/services/bank/CMakeFiles/cms_bank.dir/flags.make"
bank_archive="$build/services/bank/libcms_bank.a"
link_file="$build/services/bank/CMakeFiles/cms_serve_tests.dir/link.txt"
rebuild_source="$repo/services/bank/legacy/src/next_task.cpp"
missing_artefacts=()
for file in "$flags_make" "$bank_archive" "$link_file" "$rebuild_source"; do
  [ -f "$file" ] || missing_artefacts+=("$file")
done
if [ "${#missing_artefacts[@]}" -gt 0 ]; then
  refuse "the serve tests cannot be rebuilt from this tree — this gate relinks services/bank/legacy/src/next_task.cpp against this build's bank objects, so a cms_serve_tests copied from another machine cannot be used; missing: ${missing_artefacts[*]}; build them with: cmake --preset safety && cmake --build --preset safety --target cms_serve_tests"
fi

work="$(mktemp -d)"
port=$((56200 + (RANDOM % 300)))
database=cmslearn_visibility_gate

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

psql_db() { psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq "$@"; }

pg_cluster_prepare "$work" || { echo "  [!!] the cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "  [!!] initdb failed"; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "  [!!] pg_ctl failed"; exit 1; }
roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null 2>&1 \
  || { echo "  [!!] deploy/postgres/roles.sql failed"; exit 1; }
rm -f "$roles_script"

apply_plan_to() {
  local target="$1"
  psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $target" >/dev/null 2>&1
  PGHOST="$work" PGPORT="$port" PGDATABASE="$target" PGUSER=postgres \
    bash "$repo/tools/apply-plan.sh" >"$work/apply-$target.log" 2>&1 \
    || { echo "  [!!] apply-plan failed for $target"; tail -5 "$work/apply-$target.log"; exit 1; }
}

apply_plan_to "$database"
database_url="host=$work port=$port dbname=$database user=postgres"

everyone="$("$principal_value" everyone)"
limit="$("$principal_value" limit)"
user7="$("$principal_value" encode learner 7)"
admin8="$("$principal_value" encode administrator 8)"
team9="$("$principal_value" encode team 9)"
max_team="$("$principal_value" encode team "$limit")"
above_max="$((max_team + 1))"

decoded="$("$principal_value" decode "$user7")"
if [ "$decoded" = "learner 7" ]; then
  ok "the module encodes and decodes a learner principal"
else
  bad "the module encodes and decodes a learner principal" "decode said '$decoded'"
fi
if "$principal_value" decode 1 >/dev/null 2>&1; then
  bad "the module refuses a value outside the ranges" "decode 1 succeeded"
else
  ok "the module refuses a value outside the ranges"
fi

if [ "$("$principal_value" default learner)" = "$everyone" ]; then
  ok "a learner-created task carries the everyone row"
else
  bad "a learner-created task carries the everyone row" "$("$principal_value" default learner)"
fi
if [ -z "$("$principal_value" default administrator)" ]; then
  ok "an administrator-created task carries no rows"
else
  bad "an administrator-created task carries no rows" "$("$principal_value" default administrator)"
fi

CMSLEARN_DATABASE_URL="$database_url" \
  env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY \
  "$seeder" --content "$repo/content" >"$work/seed.log" 2>&1 \
  || { echo "  [!!] the seeder failed"; tail -5 "$work/seed.log"; exit 1; }
imported="$(psql_db -c "SELECT count(*) FROM task_visibility")"
if [ "$imported" = "0" ]; then
  ok "imported tasks carry no visibility rows"
else
  bad "imported tasks carry no visibility rows" "$imported row(s) after the import"
fi

insert_task() {
  psql_db -c "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty,
                                 time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification,
                                 solution, content_hash)
              VALUES ('$1', 1, 'draft', '$1', '$1', 800, 1000, 256, 512, 'token', 'original',
                      'pending', 'int main() {}', repeat('a', 64))" >/dev/null 2>&1
  # A row cannot be created verified (ADR 0046 §2): write the certificate it needs, then move the verification with
  # the guarded UPDATE.
  psql_db -c "INSERT INTO generation_jobs (task_id, task_version) VALUES ('$1', 1)" >/dev/null 2>&1
  psql_db -c "INSERT INTO generation_certificates (job_id, task_id, task_version, outcome, checks, commit_id, evidence)
              SELECT id, '$1', 1, 'verified', '[\"the visibility fixture\"]'::jsonb, repeat('c', 40), '{}'::jsonb
              FROM generation_jobs WHERE task_id = '$1' AND task_version = 1" >/dev/null 2>&1
  psql_db -c "UPDATE tasks SET verification = 'verified' WHERE id = '$1' AND version = 1" >/dev/null 2>&1
  psql_db -c "INSERT INTO task_topics (task_id, task_version, topic) VALUES ('$1', 1, 'io')" >/dev/null 2>&1
  # Publishing needs the certificate that came before it (ADR 0057): the row is created draft, certified, then published.
  psql_db -c "UPDATE tasks SET status = 'published' WHERE id = '$1' AND version = 1" >/dev/null 2>&1
}

# Publishing is a boundary rule now (ADR 0057): a file cannot create a published row, and a row cannot move to published
# without a verified certificate. Both refusals are printed here, beside the serving assertions they protect.
refusal="$(psql_db -c "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms,
                                          memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash)
                       VALUES ('publish-probe', 1, 'published', 'P', 'P', 800, 1000, 256, 512, 'token', 'original',
                               'pending', 'int main() {}', repeat('a', 64))" 2>&1 || true)"
if printf '%s' "$refusal" | grep -q "cannot be created published"; then
  ok "a task row cannot be created published"
else
  bad "a task row cannot be created published" "${refusal:-the insert was accepted}"
fi
refusal="$(psql_db -c "INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms,
                                          memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash)
                       VALUES ('publish-probe', 1, 'draft', 'P', 'P', 800, 1000, 256, 512, 'token', 'original',
                               'pending', 'int main() {}', repeat('a', 64))" 2>&1 || true)"
refusal="$(psql_db -c "UPDATE tasks SET status = 'published' WHERE id = 'publish-probe' AND version = 1" 2>&1 || true)"
if printf '%s' "$refusal" | grep -q "has no verified certificate, so it cannot move to published"; then
  ok "a move to published without a certificate is refused, naming the certificate"
else
  bad "a move to published without a certificate is refused, naming the certificate" "${refusal:-the update was accepted}"
fi

insert_task check-task
for value in "$everyone" "$user7" "$admin8" "$team9"; do
  psql_db -c "INSERT INTO task_visibility (task_id, principal_id) VALUES ('check-task', $value)" >/dev/null 2>&1 \
    || bad "the CHECK accepts a legal range value" "$value was refused"
done
accepted="$(psql_db -c "SELECT count(*) FROM task_visibility WHERE task_id = 'check-task'")"
if [ "$accepted" = "4" ]; then
  ok "the CHECK accepts every legal range value"
else
  bad "the CHECK accepts every legal range value" "$accepted of 4 rows landed"
fi
if psql_db -c "INSERT INTO task_visibility (task_id, principal_id) VALUES ('check-task', $everyone)" >/dev/null 2>&1; then
  bad "the primary key refuses a duplicate grant" "the second everyone row was accepted"
else
  ok "the primary key refuses a duplicate grant"
fi
for value in "-1" "1" "$above_max"; do
  if psql_db -c "INSERT INTO task_visibility (task_id, principal_id) VALUES ('check-task', $value)" >/dev/null 2>&1; then
    bad "the CHECK refuses $value" "the value was accepted"
  else
    ok "the CHECK refuses $value"
  fi
done

rebuild_serve_tests() {
  local flags_make="$build/services/bank/CMakeFiles/cms_bank.dir/flags.make"
  local archive="$build/services/bank/libcms_bank.a"
  local tests_dir="$build/services/bank"
  local link_file="$tests_dir/CMakeFiles/cms_serve_tests.dir/link.txt"
  local source="$repo/services/bank/legacy/src/next_task.cpp"
  local file
  for file in "$flags_make" "$archive" "$link_file" "$source"; do
    [ -f "$file" ] || { echo "  [!!] cannot rebuild the serve tests: missing $file" >&2; return 1; }
  done
  mkdir -p "$work/relink"
  local defines includes compiler_flags
  defines="$(sed -n 's/^CXX_DEFINES = //p' "$flags_make")"
  includes="$(sed -n 's/^CXX_INCLUDES = //p' "$flags_make")"
  compiler_flags="$(sed -n 's/^CXX_FLAGS = //p' "$flags_make")"
  eval "\"$compiler\" $defines $includes $compiler_flags -c \"$source\" -o \"$work/relink/next_task.cpp.o\"" \
    || { echo "  [!!] this tree's next_task.cpp does not compile" >&2; return 1; }
  cp "$archive" "$work/relink/libcms_bank.a"
  ar r "$work/relink/libcms_bank.a" "$work/relink/next_task.cpp.o" >/dev/null 2>&1 \
    || { echo "  [!!] cannot replace next_task in the bank archive" >&2; return 1; }
  local link_command
  link_command="$(sed -e "s|[^[:space:]]*libcms_bank\\.a|\"$work/relink/libcms_bank.a\"|" \
                       -e "s|-o cms_serve_tests|-o \"$work/relink/cms_serve_tests\"|" "$link_file")"
  ( cd "$tests_dir" && eval "$link_command" ) >"$work/relink/link.log" 2>&1 \
    || { echo "  [!!] cannot relink the serve tests"; tail -3 "$work/relink/link.log" >&2; return 1; }
  [ -x "$work/relink/cms_serve_tests" ] \
    || { echo "  [!!] the rebuilt serve tests are missing" >&2; return 1; }
  printf '%s' "$work/relink/cms_serve_tests"
}

if ! serve_tests="$(rebuild_serve_tests)"; then
  printf 'visibility gate FAILED: the serve tests could not be rebuilt from this tree (see the line above)\n' >&2
  exit 1
fi
[ -n "$serve_tests" ] && [ -x "$serve_tests" ] || refuse "the rebuilt serve tests binary is empty or not executable at ${serve_tests:-<empty>}"

# Each live case gets its own database: a case that inserts tasks must not change which task another case
# sees, and every case seeds the shipped bank itself.
live_cases=0
run_live_case() {
  local name="$1"
  live_cases=$((live_cases + 1))
  local case_database="cmslearn_visibility_case_$live_cases"
  apply_plan_to "$case_database"
  local output status
  output="$(CMSLEAN_TEST_DSN="host=$work port=$port dbname=$case_database user=postgres" \
    "$serve_tests" "$name" 2>&1)"
  status=$?
  if [ "$status" -eq 0 ] && ! grep -qi 'skipped' <<<"$output"; then
    ok "$name"
  else
    bad "$name" "$(printf '%s' "$output" | tail -6)"
  fi
}

run_live_case "the serving query follows the audience composed from a principal"
run_live_case "a task with no visibility row is never served"
run_live_case "the next task is the one in band the account has not touched"

# A session uuid must bind to the row's serial id, and the composed audience must follow that binding.
principal_a="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee01"
principal_b="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee02"
unknown_principal="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee03"
psql_db -c "INSERT INTO learner_accounts (id, handle, email, status)
            VALUES ('$principal_a', 'visibility_a', 'visibility_a@example.org', 'active')" >/dev/null 2>&1
psql_db -c "INSERT INTO learner_accounts (id, handle, email, status)
            VALUES ('$principal_b', 'visibility_b', 'visibility_b@example.org', 'active')" >/dev/null 2>&1
serial_a_stored="$(psql_db -c "SELECT serial_id FROM learner_accounts WHERE id = '$principal_a'")"
serial_a="$(CMSLEARN_DATABASE_URL="$database_url" "$principal_value" serial "$principal_a")"
if [ -n "$serial_a" ] && [ "$serial_a" = "$serial_a_stored" ]; then
  ok "a session uuid resolves to its stored serial id"
else
  bad "a session uuid resolves to its stored serial id" "lookup '$serial_a', row '$serial_a_stored'"
fi

learner_a="$("$principal_value" encode learner "$serial_a")"
audience_a="$(CMSLEARN_DATABASE_URL="$database_url" "$principal_value" audience learner "$principal_a" | tr ' ' ',')"
if [ "$audience_a" = "$everyone,$learner_a" ]; then
  ok "the request audience is everyone plus the encoded viewer"
else
  bad "the request audience is everyone plus the encoded viewer" "audience '$audience_a'"
fi

if CMSLEARN_DATABASE_URL="$database_url" "$principal_value" serial "$unknown_principal" >/dev/null 2>&1; then
  bad "the serial lookup refuses a uuid with no principal row" "a serial id was returned"
else
  ok "the serial lookup refuses a uuid with no principal row"
fi
if CMSLEARN_DATABASE_URL="$database_url" "$principal_value" audience "$unknown_principal" >/dev/null 2>&1; then
  bad "an unknown principal is refused, not widened to everyone" "an audience was composed"
else
  ok "an unknown principal is refused, not widened to everyone"
fi

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
