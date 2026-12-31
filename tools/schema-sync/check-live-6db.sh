#!/usr/bin/env bash
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
roles_file="${CMS_LIVE_ROLES_FILE:-$repo/deploy/postgres/roles.sql}"
services_dir="${CMS_LIVE_SERVICES_DIR:-$repo/services}"
build_dir="${CMS_WAVE1_BUILD_DIR:-$repo/build/safety}"
test_bin="${CMS_WAVE1_DB_TEST_BIN:-$build_dir/db/tests/cms_wave1_db_tests}"

if [ -z "${TMPDIR:-}" ]; then
  TMPDIR="$HOME/.cache/cms-learn-tmp"
  export TMPDIR
fi
mkdir -p "$TMPDIR"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql awk sed; do
  command -v "$tool" >/dev/null 2>&1 || {
    echo "check-live-6db FAILED: $tool is not installed" >&2
    exit 1
  }
done

[ -f "$roles_file" ] || { echo "check-live-6db FAILED: missing roles file: $roles_file" >&2; exit 1; }
[ -d "$services_dir" ] || { echo "check-live-6db FAILED: missing services dir: $services_dir" >&2; exit 1; }

work="$(mktemp -d "$TMPDIR/cms-6db-XXXXXX")"
port=$((56900 + (RANDOM % 250)))
services=(auth control bank classroom submission generator)

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

pass=0
fail=0
ok() { printf '  [ok] %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!] %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

run_sql() {
  local db="$1" user="$2" sql="$3"
  psql -X -q -h "$work" -p "$port" -U "$user" -d "$db" -v ON_ERROR_STOP=1 -Atc "$sql"
}

expect_sql_fail() {
  local label="$1" db="$2" user="$3" sql="$4"
  local out
  if out="$(run_sql "$db" "$user" "$sql" 2>&1)"; then
    bad "$label" "expected refusal, but succeeded"
  else
    ok "$label"
  fi
}

expect_sql_ok() {
  local label="$1" db="$2" user="$3" sql="$4"
  local out
  if out="$(run_sql "$db" "$user" "$sql" 2>&1)"; then
    ok "$label"
  else
    bad "$label" "$(printf '%s' "$out" | tr '\n' ' ' | cut -c1-180)"
  fi
}

extract_section() {
  local file="$1" section="$2"
  if [ "$section" = "up" ]; then
    awk '/^--[[:space:]]*migrate:up[[:space:]]*$/{flag=1;next} /^--[[:space:]]*migrate:down[[:space:]]*$/{flag=0} flag' "$file"
  else
    awk '/^--[[:space:]]*migrate:down[[:space:]]*$/{flag=1;next} flag' "$file"
  fi
}

gen_pw() {
  od -An -N16 -tx1 /dev/urandom | tr -d ' \n'
}

pg_cluster_prepare "$work" || { echo "check-live-6db FAILED: pg_cluster_prepare" >&2; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "check-live-6db FAILED: initdb" >&2; cat "$work/initdb.log" >&2; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "check-live-6db FAILED: pg_ctl start" >&2; cat "$work/pg.log" >&2; exit 1; }

echo "Bootstrapping roles and 6 databases from $roles_file ..."
roles_script="$work/bootstrap_roles.sql"
umask 077
{
  printf "\\set ON_ERROR_STOP on\n"
  for svc in "${services[@]}"; do
    printf "\\set %s_migrator_password '%s'\n" "$svc" "$(gen_pw)"
    printf "\\set %s_app_password '%s'\n" "$svc" "$(gen_pw)"
  done
  printf "\\set control_audit_writer_password '%s'\n" "$(gen_pw)"
  printf "\\i '%s'\n" "$roles_file"
} >"$roles_script"
chmod 600 "$roles_script"

if psql -X -h "$work" -p "$port" -U postgres -d postgres -v ON_ERROR_STOP=1 -f "$roles_script" >"$work/roles.log" 2>&1; then
  ok "roles.sql loaded via mode-0600 script with zero passwords on argv"
else
  bad "roles.sql load" "$(tail -n 5 "$work/roles.log" | tr '\n' ' ')"
  exit 1
fi
rm -f "$roles_script"

echo "Applying up -> down -> up migrations as each service migrator ..."
for svc in "${services[@]}"; do
  shopt -s nullglob
  mig_files=("$services_dir/$svc/migrations/"*.sql)
  shopt -u nullglob
  if [ "${#mig_files[@]}" -eq 0 ]; then
    bad "migration files exist for $svc" "no *.sql under $services_dir/$svc/migrations"
    exit 1
  fi
  db="cms_$svc"
  migrator="cms_${svc}_migrator"
  for mig in "${mig_files[@]}"; do
    base="$(basename "$mig" .sql)"
    up_sql="$work/${svc}_${base}_up.sql"
    extract_section "$mig" up >"$up_sql"
    if ! psql -X -h "$work" -p "$port" -U "$migrator" -d "$db" -v ON_ERROR_STOP=1 -f "$up_sql" >"$work/${svc}_${base}_up1.log" 2>&1; then
      bad "$svc $base.sql up (pass 1)" "$(tail -n 5 "$work/${svc}_${base}_up1.log" | tr '\n' ' ')"
      exit 1
    fi
  done
  for (( idx=${#mig_files[@]}-1; idx >= 0; idx-- )); do
    mig="${mig_files[$idx]}"
    base="$(basename "$mig" .sql)"
    down_sql="$work/${svc}_${base}_down.sql"
    extract_section "$mig" down >"$down_sql"
    if ! psql -X -h "$work" -p "$port" -U "$migrator" -d "$db" -v ON_ERROR_STOP=1 -f "$down_sql" >"$work/${svc}_${base}_down.log" 2>&1; then
      bad "$svc $base.sql down" "$(tail -n 5 "$work/${svc}_${base}_down.log" | tr '\n' ' ')"
      exit 1
    fi
  done
  for mig in "${mig_files[@]}"; do
    base="$(basename "$mig" .sql)"
    up_sql="$work/${svc}_${base}_up.sql"
    if ! psql -X -h "$work" -p "$port" -U "$migrator" -d "$db" -v ON_ERROR_STOP=1 -f "$up_sql" >"$work/${svc}_${base}_up2.log" 2>&1; then
      bad "$svc $base.sql up (pass 2)" "$(tail -n 5 "$work/${svc}_${base}_up2.log" | tr '\n' ' ')"
      exit 1
    fi
  done
  ok "$svc up -> down -> up across ${#mig_files[@]} migrations succeeded as $migrator"
done

echo "[1/7] Cross-DB isolation matrix & zero gateway/judge roles ..."
bad_roles="$(run_sql postgres postgres "SELECT count(*) FROM pg_roles WHERE rolname ~ '(gateway|judge)';")"
if [ "$bad_roles" = "0" ]; then
  ok "zero gateway or judge PostgreSQL roles exist"
else
  bad "zero gateway or judge PostgreSQL roles exist" "found $bad_roles matching role(s)"
fi

for owner in "${services[@]}"; do
  app_role="cms_${owner}_app"
  for target in "${services[@]}"; do
    target_db="cms_$target"
    if [ "$owner" = "$target" ]; then
      expect_sql_ok "connect allowed: $app_role -> $target_db" "$target_db" "$app_role" "SELECT current_database();"
    else
      expect_sql_fail "connect refused: $app_role -> $target_db" "$target_db" "$app_role" "SELECT current_database();"
    fi
  done
done

echo "[2/7] control audit.audit_log partition isolation & immutability ..."
zero_hash="decode(repeat('00', 32), 'hex')"
entry_hash="decode(repeat('11', 32), 'hex')"
expect_sql_ok "cms_control_audit_writer INSERT into 2026_12 partition" cms_control cms_control_audit_writer \
  "INSERT INTO audit.audit_log (recorded_at, source_service, actor_kind, actor_id, action, target_kind, target_id, outcome, request_id, prev_hash, entry_hash) VALUES ('2026-12-15 12:00:00+00', 'auth', 'service', 'auth', 'session.create', 'session', 's1', 'succeeded', 'r1', $zero_hash, $entry_hash);"
expect_sql_ok "cms_control_audit_writer INSERT into default partition" cms_control cms_control_audit_writer \
  "INSERT INTO audit.audit_log (recorded_at, source_service, actor_kind, actor_id, action, target_kind, target_id, outcome, request_id, prev_hash, entry_hash) VALUES ('2028-05-01 00:00:00+00', 'auth', 'service', 'auth', 'session.create', 'session', 's2', 'succeeded', 'r2', $zero_hash, $entry_hash);"
expect_sql_ok "cms_control_audit_writer SELECT audit.audit_log" cms_control cms_control_audit_writer \
  "SELECT count(*) FROM audit.audit_log;"
expect_sql_ok "cms_control_app SELECT audit.audit_log" cms_control cms_control_app \
  "SELECT count(*) FROM audit.audit_log;"

for part in audit.audit_log audit.audit_log_2026_12 audit.audit_log_2027_01 audit.audit_log_default; do
  expect_sql_fail "cms_control_app INSERT refused on $part" cms_control cms_control_app \
    "INSERT INTO $part (recorded_at, source_service, actor_kind, actor_id, action, target_kind, target_id, outcome, request_id, prev_hash, entry_hash) VALUES ('2026-12-16 00:00:00+00', 'x', 'service', 'x', 'a', 't', '1', 'succeeded', 'r', $zero_hash, $entry_hash);"
  expect_sql_fail "cms_control_app UPDATE refused on $part" cms_control cms_control_app \
    "UPDATE $part SET action = 'tampered';"
  expect_sql_fail "cms_control_app DELETE refused on $part" cms_control cms_control_app \
    "DELETE FROM $part;"
  expect_sql_fail "cms_control_audit_writer UPDATE refused on $part" cms_control cms_control_audit_writer \
    "UPDATE $part SET action = 'tampered';"
  expect_sql_fail "cms_control_audit_writer DELETE refused on $part" cms_control cms_control_audit_writer \
    "DELETE FROM $part;"
done

expect_sql_fail "migrator UPDATE refused by audit_log_no_mutation trigger on parent" cms_control cms_control_migrator \
  "UPDATE audit.audit_log SET action = 'tampered';"
expect_sql_fail "migrator DELETE refused by audit_log_no_mutation trigger on 2026_12" cms_control cms_control_migrator \
  "DELETE FROM audit.audit_log_2026_12;"
expect_sql_fail "migrator UPDATE refused by audit_log_no_mutation trigger on default" cms_control cms_control_migrator \
  "UPDATE audit.audit_log_default SET action = 'tampered';"
expect_sql_fail "cms_control_app TRUNCATE refused on audit.audit_log" cms_control cms_control_app \
  "TRUNCATE audit.audit_log;"
expect_sql_fail "cms_control_audit_writer TRUNCATE refused on audit.audit_log" cms_control cms_control_audit_writer \
  "TRUNCATE audit.audit_log;"

echo "[3/7] bank task_revisions certification gate & immutability ..."
sha_a="$(printf 'a%.0s' $(seq 1 64))"
sha_b="$(printf 'b%.0s' $(seq 1 64))"
expect_sql_fail "bank refuses publishing task without verified certification_records" cms_bank cms_bank_app \
  "INSERT INTO task_revisions (task_id, task_version, ownership_mode, origin, task_kind, checker_kind, status, certification_outcome, title_en, title_th, difficulty, topic_ids, time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb, allowed_languages, archive_bucket, archive_key, archive_sha256, content_hash_sha256, published_at) VALUES ('t-unverified', 1, 'platform_managed', 'original', 'batch', 'standard', 'published', 'verified', 'T', 'T', 1000, ARRAY['math'], 1000, 128, 256, ARRAY['cpp23'], 'bank', 'k', '$sha_a', '$sha_b', now());"

expect_sql_ok "bank inserts draft task revision" cms_bank cms_bank_app \
  "INSERT INTO task_revisions (task_id, task_version, ownership_mode, origin, task_kind, checker_kind, status, certification_outcome, title_en, title_th, difficulty, topic_ids, time_limit_ms, memory_used_limit_mb, memory_reserved_limit_mb, allowed_languages, archive_bucket, archive_key, archive_sha256, content_hash_sha256) VALUES ('t-cert', 1, 'platform_managed', 'original', 'batch', 'standard', 'draft', 'pending', 'Certified Task', 'Certified Task', 1200, ARRAY['math'], 1000, 128, 256, ARRAY['cpp23'], 'bank', 'k1', '$sha_a', '$sha_b');"
expect_sql_ok "bank inserts verified certification record" cms_bank cms_bank_app \
  "INSERT INTO certification_records (id, task_id, task_version, outcome, commit_id, judge_run_id, checks_json, evidence_json) VALUES (gen_random_uuid(), 't-cert', 1, 'verified', 'abc123', 'run1', '[\"examples\"]'::jsonb, '{\"ok\":true}'::jsonb);"
expect_sql_ok "bank transitions task revision to certified then published" cms_bank cms_bank_app \
  "UPDATE task_revisions SET status = 'certified', certification_outcome = 'verified' WHERE task_id = 't-cert' AND task_version = 1; UPDATE task_revisions SET status = 'published', published_at = now() WHERE task_id = 't-cert' AND task_version = 1;"
expect_sql_fail "bank refuses mutating snapshot column after publish" cms_bank cms_bank_app \
  "UPDATE task_revisions SET title_en = 'Mutated' WHERE task_id = 't-cert' AND task_version = 1;"
expect_sql_fail "bank refuses moving published task back to draft" cms_bank cms_bank_app \
  "UPDATE task_revisions SET status = 'draft' WHERE task_id = 't-cert' AND task_version = 1;"
expect_sql_fail "bank refuses DELETE on task_revisions even as migrator" cms_bank cms_bank_migrator \
  "DELETE FROM task_revisions WHERE task_id = 't-cert' AND task_version = 1;"

echo "[4/7] submission triggers & account_closed cascade erasure ..."
sub_id="00000000-0000-7000-8000-000000000001"
run_id="00000000-0000-7000-8000-000000000002"
principal_id="00000000-0000-7000-8000-000000000099"
expect_sql_ok "submission inserts parent, run, subtask, testcase" cms_submission cms_submission_app \
  "INSERT INTO submissions (id, principal_id, task_id, task_version, language, source_bucket, source_key, source_sha256, source_size_bytes) VALUES ('$sub_id', '$principal_id', 't-cert', 1, 'cpp23', 'src', 'k', '$sha_a', 120);
   INSERT INTO submission_runs (id, submission_id, run_number, target_task_id, target_task_version, reason, status) VALUES ('$run_id', '$sub_id', 1, 't-cert', 1, 'initial', 'queued');
   INSERT INTO subtask_results (run_id, subtask_position, earned_points, max_points, aggregate_verdict) VALUES ('$run_id', 0, 100, 100, 'ok');
   INSERT INTO testcase_results (run_id, subtask_position, test_ordinal, verdict, time_ms, memory_kb, score_fraction) VALUES ('$run_id', 0, 1, 'ok', 10, 1024, 1.0);
   UPDATE submissions SET active_run_id = '$run_id' WHERE id = '$sub_id';"
expect_sql_ok "submission advances run queued -> finished" cms_submission cms_submission_app \
  "UPDATE submission_runs SET status = 'finished', verdict = 'ok', finished_at = now() WHERE id = '$run_id';"
expect_sql_fail "submission refuses mutating terminal run" cms_submission cms_submission_app \
  "UPDATE submission_runs SET status = 'running' WHERE id = '$run_id';"
expect_sql_fail "submission refuses mutating child subtask of terminal run" cms_submission cms_submission_app \
  "UPDATE subtask_results SET earned_points = 0 WHERE run_id = '$run_id';"
expect_sql_fail "submission refuses mutating child testcase of terminal run" cms_submission cms_submission_app \
  "UPDATE testcase_results SET verdict = 'wrong_answer' WHERE run_id = '$run_id';"
expect_sql_fail "submission refuses lone DELETE of submission_runs (even migrator)" cms_submission cms_submission_migrator \
  "DELETE FROM submission_runs WHERE id = '$run_id';"
expect_sql_fail "submission refuses lone DELETE of subtask_results (even migrator)" cms_submission cms_submission_migrator \
  "DELETE FROM subtask_results WHERE run_id = '$run_id';"
expect_sql_fail "submission refuses lone DELETE of testcase_results (even migrator)" cms_submission cms_submission_migrator \
  "DELETE FROM testcase_results WHERE run_id = '$run_id';"
expect_sql_fail "submission_runs delete refused by app role lacking DELETE privilege" cms_submission cms_submission_app \
  "DELETE FROM submission_runs WHERE id = '$run_id';"
expect_sql_ok "account_closed cascade clears active_run_id and deletes submission" cms_submission cms_submission_app \
  "UPDATE submissions SET active_run_id = NULL WHERE id = '$sub_id'; DELETE FROM submissions WHERE id = '$sub_id';"
rem="$(run_sql cms_submission cms_submission_app "SELECT (SELECT count(*) FROM submission_runs) + (SELECT count(*) FROM subtask_results) + (SELECT count(*) FROM testcase_results);")"
if [ "$rem" = "0" ]; then
  ok "account_closed cascade left zero orphan run/subtask/testcase rows"
else
  bad "account_closed cascade left zero orphan rows" "found $rem remaining row(s)"
fi

echo "[5/7] generator 4 restored triggers & cancelled state ..."
expect_sql_fail "generator trigger refuses job starting non-queued" cms_generator cms_generator_app \
  "INSERT INTO generation_jobs (task_id, task_version, state) VALUES ('g-bad', 1, 'running');"
job_id="$(run_sql cms_generator cms_generator_app "INSERT INTO generation_jobs (task_id, task_version) VALUES ('g-cancel', 1) RETURNING id;")"
expect_sql_fail "generator trigger refuses invalid jump queued -> done" cms_generator cms_generator_app \
  "UPDATE generation_jobs SET state = 'done' WHERE id = $job_id;"
expect_sql_ok "generator allows queued -> cancelled" cms_generator cms_generator_app \
  "UPDATE generation_jobs SET state = 'cancelled' WHERE id = $job_id;"
expect_sql_fail "generator trigger refuses reopening cancelled job" cms_generator cms_generator_app \
  "UPDATE generation_jobs SET state = 'running' WHERE id = $job_id;"

job2="$(run_sql cms_generator cms_generator_app "INSERT INTO generation_jobs (task_id, task_version) VALUES ('g-cand', 1) RETURNING id;")"
art_id="$(run_sql cms_generator cms_generator_app "INSERT INTO generation_artefacts (job_id, step, kind, inline_text, digest, model_id, prompt_version, seed, call_index) VALUES ($job2, 1, 'candidates', '{}', '$sha_a', 'm', 'p1', 1, 0) RETURNING id;")"
expect_sql_fail "generator trigger refuses candidates with zero chosen" cms_generator cms_generator_app \
  "BEGIN; INSERT INTO generation_candidates (job_id, position, approach, intended_complexity, fits_bounds, plan, chosen, reason, call_artefact_id) VALUES ($job2, 1, 'a', 'O(n)', true, '{}'::jsonb, false, 'r', $art_id); COMMIT;"
expect_sql_fail "generator trigger refuses candidates with gap in positions" cms_generator cms_generator_app \
  "BEGIN;
   INSERT INTO generation_candidates (job_id, position, approach, intended_complexity, fits_bounds, plan, chosen, reason, call_artefact_id) VALUES ($job2, 1, 'a', 'O(n)', true, '{}'::jsonb, true, 'r', $art_id);
   INSERT INTO generation_candidates (job_id, position, approach, intended_complexity, fits_bounds, plan, chosen, reason, call_artefact_id) VALUES ($job2, 3, 'b', 'O(n)', true, '{}'::jsonb, false, 'r', $art_id);
   COMMIT;"
expect_sql_ok "generator accepts contiguous candidates with exactly one chosen" cms_generator cms_generator_app \
  "BEGIN;
   INSERT INTO generation_candidates (job_id, position, approach, intended_complexity, fits_bounds, plan, chosen, reason, call_artefact_id) VALUES ($job2, 1, 'a', 'O(n)', true, '{}'::jsonb, true, 'r', $art_id);
   INSERT INTO generation_candidates (job_id, position, approach, intended_complexity, fits_bounds, plan, chosen, reason, call_artefact_id) VALUES ($job2, 2, 'b', 'O(n)', true, '{}'::jsonb, false, 'r', $art_id);
   COMMIT;"
expect_sql_fail "generator trigger refuses deleting cited artefact (even migrator)" cms_generator cms_generator_migrator \
  "DELETE FROM generation_artefacts WHERE id = $art_id;"

echo "[6/7] auth & classroom CHECK constraints ..."
p_auth="$(run_sql cms_auth cms_auth_app "INSERT INTO principals (id, kind, email, display_name, status) VALUES (gen_random_uuid(), 'learner', 'a@example.org', 'A', 'active') RETURNING id;")"
expect_sql_fail "auth refuses invalid PAT prefix" cms_auth cms_auth_app \
  "INSERT INTO personal_access_tokens (id, principal_id, label, token_prefix, token_hash, scopes, expires_at) VALUES (gen_random_uuid(), '$p_auth', 'tok', 'bad_prefix', $zero_hash, ARRAY['content:read'], now() + interval '1 day');"
expect_sql_ok "auth accepts valid PAT prefix" cms_auth cms_auth_app \
  "INSERT INTO personal_access_tokens (id, principal_id, label, token_prefix, token_hash, scopes, expires_at) VALUES (gen_random_uuid(), '$p_auth', 'tok', 'cmsl_pat_AbCd1234', $zero_hash, ARRAY['content:read'], now() + interval '1 day');"

org_id="$(run_sql cms_classroom cms_classroom_app "INSERT INTO organizations (id, slug, name) VALUES (gen_random_uuid(), 'org-one', 'Org One') RETURNING id;")"
cls1="$(run_sql cms_classroom cms_classroom_app "INSERT INTO classrooms (id, organization_id, slug, title, term_label) VALUES (gen_random_uuid(), '$org_id', 'cls-one', 'Class One', '2026') RETURNING id;")"
cls2="$(run_sql cms_classroom cms_classroom_app "INSERT INTO classrooms (id, organization_id, slug, title, term_label) VALUES (gen_random_uuid(), '$org_id', 'cls-two', 'Class Two', '2026') RETURNING id;")"
asg1="$(run_sql cms_classroom cms_classroom_app "INSERT INTO assignments (id, classroom_id, title, task_id, task_version) VALUES (gen_random_uuid(), '$cls1', 'HW1', 't-cert', 1) RETURNING id;")"
expect_sql_fail "classroom refuses NaN float in gradebook_entries" cms_classroom cms_classroom_app \
  "INSERT INTO gradebook_entries (assignment_id, principal_id, in_window_score) VALUES ('$asg1', '$p_auth', 'NaN'::float8);"
expect_sql_fail "classroom refuses cross-classroom assignment mismatch in similarity_runs" cms_classroom cms_classroom_app \
  "INSERT INTO similarity_runs (id, classroom_id, assignment_id, languages, requested_by_principal_id) VALUES (gen_random_uuid(), '$cls2', '$asg1', ARRAY['cpp23'], '$p_auth');"
sim_run="$(run_sql cms_classroom cms_classroom_app "INSERT INTO similarity_runs (id, classroom_id, assignment_id, languages, requested_by_principal_id) VALUES (gen_random_uuid(), '$cls1', '$asg1', ARRAY['cpp23'], '$p_auth') RETURNING id;")"
expect_sql_fail "classroom refuses reversed similarity pair ordering" cms_classroom cms_classroom_app \
  "INSERT INTO similarity_pairs (id, run_id, left_submission_id, right_submission_id, left_principal_id, right_principal_id, similarity_score, idf_filtered_overlap) VALUES (gen_random_uuid(), '$sim_run', '00000000-0000-7000-8000-000000000010', '00000000-0000-7000-8000-000000000001', '$p_auth', '$p_auth', 0.8, 0.7);"

echo "[7/7] Live cms_wave1_db_tests ..."
if [ -x "$test_bin" ]; then
  if CMS_WAVE1_AUTH_DSN="host=$work port=$port dbname=cms_auth user=cms_auth_app" \
     CMS_WAVE1_AUTH_MIGRATOR_DSN="host=$work port=$port dbname=cms_auth user=cms_auth_migrator" \
     CMS_WAVE1_CONTROL_DSN="host=$work port=$port dbname=cms_control user=cms_control_app" \
     "$test_bin"; then
    ok "cms_wave1_db_tests passed live against PostgreSQL"
  else
    bad "cms_wave1_db_tests live run" "binary exited non-zero"
  fi
elif [ "${CMS_LIVE_SKIP_CPP_TESTS:-0}" = "1" ]; then
  echo "  [skip] cms_wave1_db_tests skipped (CMS_LIVE_SKIP_CPP_TESTS=1)"
else
  bad "cms_wave1_db_tests binary present" "missing executable at $test_bin (set CMS_LIVE_SKIP_CPP_TESTS=1 to skip)"
fi

echo "check-live-6db summary: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
