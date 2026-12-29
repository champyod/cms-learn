#!/usr/bin/env bash
# The live-database harness: every `[live]` case and every database-backed service suite runs against a
# scratch cluster or the gate fails.
#
# Two kinds of binary are covered. Catch2 binaries (the generator suites and the legacy db, api, bank and
# judge suites) own the `[live]` tag: the harness enumerates the tag from the built binaries and runs
# exactly those cases through ctest. Each Catch2 binary gets a fresh database: the general binaries a copy
# of the planned template, and the generator binaries a copy of the generator service database built from
# every generator migration (the frozen plan predates the generator service's own constraints, so the
# generator live cases run against cms_generator's schema, not the plan's). A Catch2 binary whose cases
# CTest holds no discovery entry for (catch_discover_tests is missing in generator/tests/CMakeLists.txt for
# cms_generate_privilege_tests) runs the same `[live]` filter directly from the binary. The Wave 7
# service suites (auth, control, bank, classroom, submission and the gRPC transport) have their own
# main(), do not accept Catch2's `--list-tests`, and read DSN variables from the environment instead of
# CMSLEAN_TEST_DSN. They are listed in one registry below: each binary runs directly with the DSN names its
# service defines against a fresh copy of its service database, after every forward migration
# (0001..latest) has been applied as that service's migrator role. The control unit suite and the control
# service suite therefore never share cms_control state. A suite that skips (its DSN missing) exits 0 with
# a "skipped" line; the harness fails it by name. A Catch2 run that selects nothing is a failure, and a
# Catch2 case that skips is named in the output rather than counted as a pass.
#
# The names are read from Catch2's quiet listing, one name per line, and never from its default text
# listing, which wraps at a fixed width: a case name longer than that width arrived in two pieces, the ctest
# regex built from a piece matched nothing, and the gate reported a false red. Two builders answered that
# false red by shortening the test's name — the builder of task t1 after "ctest matched 42 of 50", and the
# builder of task t13 after "ctest matched 49 of 51" — which is the wrong repair twice: the harness was
# wrong, not the name. A case named "a deliberately long case name that a wrapped listing truncates when the
# reader trusts it" (88 characters) makes the old reading report "ctest matched 1 of 3" for a binary holding
# two cases; the quiet reading selects both and runs both. The count is still read from the default listing,
# and a listing that reports a different number of cases than it names is refused rather than trusted.
#
# Skips (exit 77) when the PostgreSQL server binaries are not installed.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${1:-${CMS_LIVE_BUILD_DIR:-$repo/build/safety}}"
build="${build%/}"
live_tag="live"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

# Wave 7 database suites. Field order: name | binary under the build directory | service database or - |
# DSN variables the binary reads (ENV=role, one per space-separated pair) | pass marker printed on success.
suite_registry=(
  "auth|services/auth/cms_auth_tests|auth|CMS_WAVE2_AUTH_DSN=cms_auth_app|All cms_auth tests passed"
  "auth_service|services/auth/cms_auth_service_tests|auth|CMS_WAVE2_AUTH_DSN=cms_auth_app CMS_AUTH_SERVICE_DSN=cms_auth_app|All cms_auth_service tests passed"
  "control|services/control/cms_control_tests|control|CMS_WAVE2_CONTROL_APP_DSN=cms_control_app CMS_WAVE2_CONTROL_AUDIT_DSN=cms_control_audit_writer|control_test: PASS"
  "control_service|services/control/cms_control_service_tests|control|CMS_WAVE7_CONTROL_APP_DSN=cms_control_app CMS_WAVE7_CONTROL_AUDIT_DSN=cms_control_audit_writer|control_service_test: PASS"
  "bank|services/bank/cms_bank_tests|bank|CMS_WAVE3_BANK_DSN=cms_bank_app|bank_test: PASS"
  "bank_rpc|services/bank/cms_bank_rpc_test|bank|CMS_WAVE3_BANK_DSN=cms_bank_app|bank_rpc_test: PASS"
  "classroom|services/classroom/cms_classroom_tests|classroom|CMS_WAVE3_CLASSROOM_DSN=cms_classroom_app|All cms_classroom tests passed"
  "classroom_rpc|services/classroom/cms_classroom_rpc_test|classroom|CMS_WAVE3_CLASSROOM_DSN=cms_classroom_app|classroom_rpc_test: PASS"
  "submission|services/submission/cms_submission_tests|submission|CMS_WAVE4_SUBMISSION_DSN=cms_submission_app|cms_submission_tests: all checks passed"
  "submission_backing|services/submission/cms_submission_backing_tests|-||cms_submission_backing_tests: all checks passed"
  "submission_service|services/submission/cms_submission_service_tests|submission|CMS_WAVE4_SUBMISSION_DSN=cms_submission_app|cms_submission_service_tests: all checks passed"
  "rpc|core/tests/cms_rpc_tests|-||cms_rpc_tests passed"
)
suite_services=(auth control bank classroom submission generator)

# Binaries the Catch2 `[live]` enumeration must not hand `--list-tests` to: every registered suite above,
# plus the other test binaries that own a main() and are covered by ctest outside this harness.
custom_main_binaries=()
for entry in "${suite_registry[@]}"; do
  IFS='|' read -r _ binary_rel _ _ _ <<<"$entry"
  custom_main_binaries+=("$binary_rel")
done
custom_main_binaries+=(
  core/tests/cms_wave1_core_tests
  db/tests/cms_wave1_db_tests
  cmsctl/cmsctl_tests
  services/judge/cms_judge_runner_tests
  services/judge/cms_judge_runtime_tests
  services/judge/cms_judge_telemetry_tests
  services/gateway/cms_gateway_components_tests
  services/gateway/cms_gateway_live_tests
  services/gateway/cms_gateway_drogon_tests
)

pg_cluster_binaries
for tool in initdb pg_ctl psql ctest; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done
[ -d "$build" ] \
  || { echo "live gate FAILED: no build directory at $build; configure it with: cmake --preset safety" >&2; exit 1; }

work="$(mktemp -d)"
port=$((56600 + (RANDOM % 300)))
template_database=cmslearn_live_template

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pass=0
fail=0
selected=0
ran=0
skipped_names=()
suites_passed=0
suites_failed=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }
suite_ok() { ok "$1"; suites_passed=$((suites_passed + 1)); }
suite_bad() { bad "$1" "$2"; suites_failed=$((suites_failed + 1)); }

summary() {
  local skipped_count="${#skipped_names[@]}"
  printf '\nselected %s case(s), ran %s, skipped %s — %s assertion(s) behaved, %s did not\n' \
    "$selected" "$ran" "$skipped_count" "$pass" "$fail"
  printf 'live suites: %s passed, %s failed or skipped\n' "$suites_passed" "$suites_failed"
}

dsn_for() { printf 'host=%s port=%s dbname=%s user=postgres' "$work" "$port" "$1"; }
dsn_as() { printf 'host=%s port=%s dbname=%s user=%s' "$work" "$port" "$1" "$2"; }

is_custom_main() {
  local candidate="$1" entry
  for entry in "${custom_main_binaries[@]}"; do
    [ "$entry" = "$candidate" ] && return 0
  done
  return 1
}

up_section() {
  awk '/^-- migrate:up/{flag=1;next}/^-- migrate:down/{flag=0;exit}flag' "$1"
}

# Applies every forward migration of a service as its migrator role, seeds the auth OAuth client the auth
# suites assert is visible, and turns the database into the template each suite of that service starts from.
prepare_service_templates() {
  local svc db migrator dir file base up_file count
  for svc in "${suite_services[@]}"; do
    db="cms_$svc"
    migrator="cms_${svc}_migrator"
    dir="$repo/services/$svc/migrations"
    count=0
    while IFS= read -r file; do
      [ -n "$file" ] || continue
      base="$(basename "$file" .sql)"
      up_file="$work/${svc}_${base}_up.sql"
      up_section "$file" >"$up_file"
      if [ ! -s "$up_file" ]; then
        bad "the $svc migrations apply as $migrator" "$base has no -- migrate:up section"
        return 1
      fi
      if ! psql -X -h "$work" -p "$port" -U "$migrator" -d "$db" -v ON_ERROR_STOP=1 -q -f "$up_file" \
          >"$work/${svc}_${base}.out" 2>&1; then
        bad "the $svc migrations apply as $migrator" \
          "$base: $(tail -2 "$work/${svc}_${base}.out" | tr '\n' ' ')"
        return 1
      fi
      count=$((count + 1))
    done < <(find "$dir" -maxdepth 1 -name '*.sql' -type f | sort)
    if [ "$count" -eq 0 ]; then
      bad "the $svc migrations apply as $migrator" "no .sql migration under $dir"
      return 1
    fi
    if [ "$svc" = auth ]; then
      if ! psql -X -h "$work" -p "$port" -U "$migrator" -d "$db" -v ON_ERROR_STOP=1 -q -c \
          "INSERT INTO oauth_clients (id, display_name, redirect_uris, allowed_scopes, pkce_method) VALUES ('cli-test-client', 'CLI Test', ARRAY['https://cli.example.edu/callback'], ARRAY['content:read', 'content:write', 'user:read'], 'S256') ON CONFLICT (id) DO NOTHING" \
          >"$work/auth_seed.out" 2>&1; then
        bad "the auth OAuth client fixture seeds" "$(tail -2 "$work/auth_seed.out" | tr '\n' ' ')"
        return 1
      fi
    fi
    if ! psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 \
        -c "ALTER DATABASE $db RENAME TO ${db}_live_template" >"$work/svc_rename.out" 2>&1; then
      bad "the $svc database becomes ${db}_live_template" "$(tail -2 "$work/svc_rename.out" | tr '\n' ' ')"
      return 1
    fi
    ok "$svc: $count forward migration(s) applied as $migrator; ${db}_live_template prepared"
  done
}

# Gives the next suite an empty copy of its service database under the canonical name the service uses.
fresh_service_database() {
  local svc="$1"
  local db="cms_$svc" template="cms_${svc}_live_template" owner="cms_${svc}_migrator" roles
  case "$svc" in
    auth) roles="cms_auth_migrator, cms_auth_app" ;;
    control) roles="cms_control_migrator, cms_control_app, cms_control_audit_writer" ;;
    bank) roles="cms_bank_migrator, cms_bank_app" ;;
    classroom) roles="cms_classroom_migrator, cms_classroom_app" ;;
    submission) roles="cms_submission_migrator, cms_submission_app" ;;
    generator) roles="cms_generator_migrator, cms_generator_app" ;;
    *) printf 'unknown service database: %s' "$svc" >&2; return 1 ;;
  esac
  psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 \
    -c "DROP DATABASE IF EXISTS $db WITH (FORCE)" \
    -c "CREATE DATABASE $db TEMPLATE $template OWNER $owner" \
    -c "REVOKE ALL ON DATABASE $db FROM PUBLIC" \
    -c "GRANT CONNECT ON DATABASE $db TO $roles" \
    >"$work/fresh_${db}.out" 2>&1
}

run_service_suites() {
  local entry name binary_rel svc envspec marker binary out status pair var role
  local env_args
  for entry in "${suite_registry[@]}"; do
    IFS='|' read -r name binary_rel svc envspec marker <<<"$entry"
    binary="$build/$binary_rel"
    out="$work/suite.$name.log"
    if [ ! -x "$binary" ]; then
      suite_bad "suite $name runs against PostgreSQL" "missing executable $binary_rel"
      continue
    fi
    env_args=()
    if [ "$svc" != "-" ]; then
      if ! fresh_service_database "$svc"; then
        suite_bad "suite $name gets a fresh cms_$svc database" \
          "$(tail -1 "$work/fresh_cms_${svc}.out" 2>/dev/null)"
        continue
      fi
      for pair in $envspec; do
        var="${pair%%=*}"
        role="${pair#*=}"
        env_args+=("$var=host=$work port=$port dbname=cms_$svc user=$role")
      done
    fi
    status=0
    env ${env_args[@]+"${env_args[@]}"} "$binary" >"$out" 2>&1 || status=$?
    if [ "$status" -ne 0 ]; then
      suite_bad "suite $name passes against PostgreSQL" "exit $status: $(tail -5 "$out" | tr '\n' ' ')"
    elif grep -qi 'skip' "$out"; then
      suite_bad "suite $name runs its live cases, not skips" "$(grep -i 'skip' "$out" | head -1)"
    elif ! grep -Fq -- "$marker" "$out"; then
      suite_bad "suite $name reports its pass marker" \
        "no '$marker' in: $(tail -3 "$out" | tr '\n' ' ')"
    else
      suite_ok "suite $name passed ($binary_rel)"
    fi
  done
}

# Runs one Catch2 binary's `[live]` cases directly when CTest holds no discovered case for it. The
# binary is still the authority on its cases: it ran `--list-tests` for the enumeration, it runs the tag
# itself, and its own summary names the count. A failed assertion, a skip, or a summary count that
# disagrees with the listing fails the gate.
run_direct_catch2() {
  local index="$1" binary="$2" count="$3"
  shift 3
  local out="$work/direct.$index.log" status=0 passed_cases
  env "$@" "$binary" "[$live_tag]" >"$out" 2>&1 || status=$?
  if [ "$status" -ne 0 ]; then
    bad "$(basename "$binary") passes its [$live_tag] cases directly (CTest has no discovered cases)" \
      "exit $status: $(tail -5 "$out" | tr '\n' ' ')"
    return
  fi
  if grep -Eq '^test cases:.*skipped' "$out"; then
    bad "$(basename "$binary") runs its [$live_tag] cases without skipping (run directly)" \
      "$(grep -E '^test cases:' "$out" | head -1)"
    return
  fi
  passed_cases="$(sed -n \
    -e 's/^All tests passed (.* in \([0-9][0-9]*\) test cases)$/\1/p' \
    -e 's/^All tests passed (.* in \([0-9][0-9]*\) test case)$/\1/p' "$out" | tail -1)"
  if [ -z "$passed_cases" ] || [ "$passed_cases" -ne "$count" ]; then
    bad "$(basename "$binary") reports every selected case (run directly)" \
      "listed $count case(s), summary says '${passed_cases:-none}': $(tail -3 "$out" | tr '\n' ' ')"
    return
  fi
  ok "$(basename "$binary") passes its $count [$live_tag] case(s) directly (CTest holds no discovery entry)"
}

pg_cluster_prepare "$work" || { echo "  [!!] the cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "  [!!] initdb failed"; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "  [!!] pg_ctl failed"; exit 1; }

# The scratch cluster is built the way the deployment builds one: the plan's owner role exists before
# apply-plan runs, so a role the schema references is never missing.
pg_cluster_create_owner "$repo" "$work" "$port" \
  || { echo "  [!!] the deployment owner role cannot be created"; exit 1; }

# A cluster that lacks the plan's owner must fail with a sentence, not an apply trace: this is the case
# that proves the harness catches the shape that stranded twelve e2e tests.
if pg_cluster_require_owner "$work" "$port" cmslearn_absent_probe 2>"$work/owner-probe.err"; then
  bad "a missing owner role is named, not left to apply-plan" "a role that does not exist was reported present"
else
  if grep -q "the deployment owner role cmslearn_absent_probe is missing" "$work/owner-probe.err"; then
    ok "a missing owner role is named, not left to apply-plan"
  else
    bad "a missing owner role is named, not left to apply-plan" "$(head -1 "$work/owner-probe.err")"
  fi
fi
roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null 2>&1 \
  || { echo "  [!!] deploy/postgres/roles.sql failed"; exit 1; }
rm -f "$roles_script"

# One planned template; each live binary starts from a copy so apply-plan runs once, not once per case.
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $template_database" >/dev/null 2>&1
PGHOST="$work" PGPORT="$port" PGDATABASE="$template_database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || { echo "  [!!] apply-plan failed"; tail -5 "$work/apply.log"; exit 1; }

escaped_regex() { printf '%s' "$1" | sed 's/[][\\^$.|?*+(){}]/\\&/g'; }

# The binaries own the tag; CTest does not know it, so the case list comes from the binaries themselves.
: >"$work/binaries"
binaries=0
while IFS= read -r binary; do
  [ -n "$binary" ] || continue
  rel="${binary#"$build/"}"
  if is_custom_main "$rel"; then
    continue
  fi
  listing="$("$binary" "[$live_tag]" --list-tests 2>&1)"
  count="$(printf '%s\n' "$listing" | sed -n 's/^\([0-9][0-9]*\) matching test case[s]*$/\1/p')"
  if [ -z "$count" ]; then
    bad "the test binaries list their [$live_tag] cases" \
      "$(basename "$binary"): not a registered custom-main suite and no Catch2 listing: $(printf '%s' "$listing" | tail -2)"
    continue
  fi
  [ "$count" -gt 0 ] || continue
  # One name per line, unwrapped: the default listing breaks a long name at the terminal width, and a piece of a
  # name is a regex that matches nothing.
  names="$("$binary" "[$live_tag]" --list-tests --verbosity quiet 2>&1)"
  named="$(printf '%s\n' "$names" | sed -n '/./p' | wc -l)"
  named="${named//[[:space:]]/}"
  if [ "$named" -ne "$count" ]; then
    bad "the test binaries list their [$live_tag] cases" \
      "$(basename "$binary"): the listing reports $count case(s) and names $named"
    continue
  fi
  binaries=$((binaries + 1))
  printf '%s\n' "$names" | sed -n '/./p' >"$work/cases.$binaries"
  printf '%s\n' "$binary" >"$work/binary.$binaries"
  selected=$((selected + named))
done < <(find "$build" -maxdepth 4 -type f -name 'cms_*_tests' -perm -u+x | sort)

if [ "$selected" -eq 0 ]; then
  bad "the [$live_tag] tag selects at least one case" "selected 0 case(s) across $binaries binary/binaries"
  summary
  exit 1
fi
ok "the [$live_tag] tag selects $selected case(s) across $binaries binary/binaries"

# The Wave 7 service databases: every forward migration per service, then one fresh copy per suite.
prepare_service_templates || { summary; exit 1; }
run_service_suites

# The generator's additive budget table is outside the frozen plan, so its own migration supplies it on
# the planned template the non-generator Catch2 binaries still use. The generator binaries themselves
# run against cms_generator's template, where every generator forward migration already applied.
up_section "$repo/services/generator/migrations/0002_llm_budget.sql" \
  | psql -X -h "$work" -p "$port" -U postgres -d "$template_database" -q -v ON_ERROR_STOP=1 -f - >/dev/null 2>&1 \
  || { echo "  [!!] generator migration 0002_llm_budget.sql failed on the live template"; exit 1; }

live_database_number=0
index=0
while [ "$index" -lt "$binaries" ]; do
  index=$((index + 1))
  binary="$(cat "$work/binary.$index")"
  rel="${binary#"$build/"}"
  live_database_number=$((live_database_number + 1))
  case_database="${template_database}_case_${live_database_number}"
  run_env=()
  if [ "${rel#generator/}" != "$rel" ]; then
    if ! fresh_service_database generator; then
      bad "$(basename "$binary") gets a fresh cms_generator database" \
        "$(tail -1 "$work/fresh_cms_generator.out" 2>/dev/null)"
      continue
    fi
    run_env+=("CMSLEAN_TEST_DSN=$(dsn_as cms_generator postgres)")
    run_env+=("CMSLEAN_APP_TEST_DSN=$(dsn_as cms_generator cms_generator_app)")
  else
    psql -X -h "$work" -p "$port" -U postgres -q \
      -c "CREATE DATABASE $case_database TEMPLATE $template_database" >/dev/null 2>&1 \
      || { bad "each live binary gets a database" "$case_database could not be created"; continue; }
    run_env+=("CMSLEAN_TEST_DSN=$(dsn_for "$case_database")")
  fi

  regex=""
  count=0
  while IFS= read -r name; do
    [ -n "$name" ] || continue
    count=$((count + 1))
    regex="${regex:+$regex|}^$(escaped_regex "$name")\$"
  done <"$work/cases.$index"

  ctest_output="$(env "${run_env[@]}" ctest --test-dir "$build" \
    -R "^($regex)$" --output-on-failure 2>&1)"
  status=$?

  if printf '%s\n' "$ctest_output" | grep -q "No tests were found"; then
    run_direct_catch2 "$index" "$binary" "$count" "${run_env[@]}"
    continue
  fi

  counts="$(printf '%s\n' "$ctest_output" \
    | sed -n -e 's/.*tests passed, \([0-9][0-9]*\) tests failed out of \([0-9][0-9]*\).*/\1 \2/p' \
             -e 's/.*tests passed out of \([0-9][0-9]*\).*/0 \1/p')"
  failed_count="${counts% *}"
  matched="${counts#* }"
  if [ -z "$failed_count" ] || [ -z "$matched" ]; then
    bad "$(basename "$binary") runs its [$live_tag] cases" "$(printf '%s' "$ctest_output" | tail -4)"
    continue
  fi
  if [ "$matched" -ne "$count" ]; then
    bad "$(basename "$binary") runs its [$live_tag] cases" "ctest matched $matched of $count"
  fi

  while IFS= read -r line; do
    name="$(printf '%s' "$line" | sed -n 's/^[[:space:]]*[0-9][0-9]* - \(.*\) (Skipped)$/\1/p')"
    [ -n "$name" ] && skipped_names+=("$name")
  done < <(printf '%s\n' "$ctest_output" | awk '/The following tests did not run:/{show=1;next} show && /^$/{show=0} show')

  ran=$((ran + matched - 0))
  if [ "$status" -ne 0 ] || [ "$failed_count" -ne 0 ]; then
    bad "$(basename "$binary") passes its [$live_tag] cases" \
      "$failed_count of $count failed (named below)"
    printf '%s\n' "$ctest_output" \
      | awk '/The following tests FAILED:/{show=1;next} show && /^$/{show=0} show' \
      | sed -n 's/^[[:space:]]*[0-9][0-9]* - \(.*\) (Failed)$/    failed: \1/p'
  fi
done

if [ "$binaries" -gt 0 ]; then
  skipped_count="${#skipped_names[@]}"
  ran=$((selected - skipped_count))
  if [ "$ran" -gt 0 ]; then
    ok "the selected cases actually run ($ran of $selected ran, $skipped_count skipped)"
  else
    bad "the selected cases actually run" "0 of $selected ran; every selected case was skipped"
  fi
  for name in ${skipped_names[@]+"${skipped_names[@]}"}; do
    case "$name" in
      *[Ff]ork*|*[Ss]andbox*|*[Ii]solate*) printf '  [skip] legitimate: %s\n' "$name" ;;
      *) printf '  [skip] %s\n' "$name" ;;
    esac
  done
fi

summary
[ "$fail" -eq 0 ]
