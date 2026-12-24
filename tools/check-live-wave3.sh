#!/usr/bin/env bash
# Live Wave 3 verification harness: boots a scratch PostgreSQL 18+ cluster, loads deploy/postgres/roles.sql
# and every service forward migration (0001, 0002, ...), then runs cms_bank_tests and cms_classroom_tests under
# ASan+UBSan against real least-privilege database roles. A skipped live case fails the run.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${CMS_WAVE1_BUILD_DIR:-$repo/build/wave1-safety}"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql; do
  command -v "$tool" >/dev/null 2>&1 || { echo "live-wave3 FAILED: $tool is not installed" >&2; exit 1; }
done

bank_bin="$build/services/bank/cms_bank_tests"
classroom_bin="$build/services/classroom/cms_classroom_tests"
for bin in "$bank_bin" "$classroom_bin"; do
  [ -x "$bin" ] || { echo "live-wave3 FAILED: missing executable $bin" >&2; exit 1; }
done

scratch_base="${TMPDIR:-${HOME}/.cache/cms-learn-tmp}"
mkdir -p "$scratch_base"
work="$(mktemp -d "$scratch_base/cms-live-w3-XXXXXX")"
roles_script=""
port=$((57100 + (RANDOM % 300)))

cleanup() {
  local rc=$?
  if [ -n "$roles_script" ] && [ -f "$roles_script" ]; then
    rm -f "$roles_script"
  fi
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
  return "$rc"
}
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

pg_cluster_prepare "$work"
pg_cluster_init "$work" >"$work/initdb.log" 2>&1
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1

rand_pw() {
  od -An -tx1 -N16 /dev/urandom | tr -d ' \n'
}

auth_mig_pw="$(rand_pw)"
auth_app_pw="$(rand_pw)"
ctrl_mig_pw="$(rand_pw)"
ctrl_app_pw="$(rand_pw)"
ctrl_audit_pw="$(rand_pw)"
bank_mig_pw="$(rand_pw)"
bank_app_pw="$(rand_pw)"
class_mig_pw="$(rand_pw)"
class_app_pw="$(rand_pw)"
sub_mig_pw="$(rand_pw)"
sub_app_pw="$(rand_pw)"
gen_mig_pw="$(rand_pw)"
gen_app_pw="$(rand_pw)"

umask 077
roles_script="$(mktemp "$work/roles-XXXXXX.sql")"
chmod 600 "$roles_script"
cat >"$roles_script" <<EOF
\\set auth_migrator_password '$auth_mig_pw'
\\set auth_app_password '$auth_app_pw'
\\set control_migrator_password '$ctrl_mig_pw'
\\set control_app_password '$ctrl_app_pw'
\\set control_audit_writer_password '$ctrl_audit_pw'
\\set bank_migrator_password '$bank_mig_pw'
\\set bank_app_password '$bank_app_pw'
\\set classroom_migrator_password '$class_mig_pw'
\\set classroom_app_password '$class_app_pw'
\\set submission_migrator_password '$sub_mig_pw'
\\set submission_app_password '$sub_app_pw'
\\set generator_migrator_password '$gen_mig_pw'
\\set generator_app_password '$gen_app_pw'
\\i '$repo/deploy/postgres/roles.sql'
EOF

psql -X -h "$work" -p "$port" -U postgres -v ON_ERROR_STOP=1 -q -f "$roles_script" >/dev/null
rm -f "$roles_script"
roles_script=""

apply_up() {
  local svc="$1" db="$2" role="$3" pw="$4"
  local sql_file base up_file
  for sql_file in "$repo/services/$svc/migrations/"*.sql; do
    [ -f "$sql_file" ] || continue
    base="$(basename "$sql_file" .sql)"
    up_file="$work/${svc}_${base}_up.sql"
    awk '/^-- migrate:up/{flag=1;next}/^-- migrate:down/{flag=0}flag' "$sql_file" >"$up_file"
    PGPASSWORD="$pw" psql -X -h "$work" -p "$port" -U "$role" -d "$db" -v ON_ERROR_STOP=1 -q -f "$up_file" >/dev/null
    echo "  [ok] $svc $base.sql applied as $role"
  done
}

apply_up auth cms_auth cms_auth_migrator "$auth_mig_pw"
apply_up control cms_control cms_control_migrator "$ctrl_mig_pw"
apply_up bank cms_bank cms_bank_migrator "$bank_mig_pw"
apply_up classroom cms_classroom cms_classroom_migrator "$class_mig_pw"
apply_up submission cms_submission cms_submission_migrator "$sub_mig_pw"
apply_up generator cms_generator cms_generator_migrator "$gen_mig_pw"

export ASAN_OPTIONS="detect_leaks=1:abort_on_error=1:strict_string_checks=1"
export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"

run_live() {
  local name="$1" var="$2" bin="$3" dsn="$4"
  local out="$work/${name}.log"
  if ! env "$var=$dsn" "$bin" >"$out" 2>&1; then
    cat "$out" >&2
    echo "live-wave3 FAILED: $name" >&2
    exit 1
  fi
  if grep -q "skipped" "$out"; then
    cat "$out" >&2
    echo "live-wave3 FAILED: $name skipped its live cases" >&2
    exit 1
  fi
  cat "$out"
}

echo "[1/2] Running live cms_bank_tests (cms_bank_app) ..."
run_live bank CMS_WAVE3_BANK_DSN "$bank_bin" \
  "host=$work port=$port dbname=cms_bank user=cms_bank_app password=$bank_app_pw"

echo "[2/2] Running live cms_classroom_tests (cms_classroom_app) ..."
run_live classroom CMS_WAVE3_CLASSROOM_DSN "$classroom_bin" \
  "host=$work port=$port dbname=cms_classroom user=cms_classroom_app password=$class_app_pw"

echo "live-wave3 summary: ALL 2 Wave 3 test suites passed live against PostgreSQL 18+"
