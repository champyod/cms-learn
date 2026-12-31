#!/usr/bin/env bash
# Weekly restore drill - runs only on the isolated verifier host under an operator-unlocked offline
# key gate (ADR 0085). The private PGP key is never stored on the production or backup-upload host;
# the operator unlocks it for the duration of the drill, as an unprivileged user (pg_ctl refuses root).
#
# Full drill (real PITR):
#   1. wal-g backup-fetch into an empty scratch PGDATA with the offline private key
#   2. write recovery.signal + recovery_target_time + restore_command (wal-g wal-fetch)
#   3. start the restored server, wait for WAL replay to the target and promotion, measure RTO
#   4. verify all six logical databases, audit.audit_log hash chain, zero resurrected closed-account
#      submissions, Garage data + meta restore, and a manifest-driven S3 fetch of every DB
#      source_sha256 object from the restored Garage server
#
# Usage:
#   restore-drill.sh --preflight          prove host/key/tool gates without touching any database
#   restore-drill.sh --check-manifest F   verify a "bucket key sha256" manifest via S3 fetch
#   restore-drill.sh                      run the full restore drill on the isolated verifier host
set -euo pipefail

RTO_DEADLINE_SECONDS="${RTO_DEADLINE_SECONDS:-1800}"
LOGICAL_DATABASES=(cms_auth cms_control cms_bank cms_classroom cms_submission cms_generator)
RESTORE_DRILL_SCRATCH_ROOT="${RESTORE_DRILL_SCRATCH_ROOT:-/var/lib/cms-learn/restore-drill}"
PGDATA="${PGDATA:-${RESTORE_DRILL_SCRATCH_ROOT}/pgdata}"
GARAGE_RESTORE_DIR="${GARAGE_RESTORE_DIR:-/var/lib/garage-restore}"
GARAGE_DATA_DIR="${GARAGE_DATA_DIR:-/var/lib/garage/data}"
GARAGE_META_DIR="${GARAGE_META_DIR:-/var/lib/garage/meta}"
GARAGE_SNAPSHOTS_DIR="${GARAGE_SNAPSHOTS_DIR:-/var/lib/garage/snapshots}"
GARAGE_PID=""
RESTORE_DRILL_UNPRIVILEGED_CHECK="${RESTORE_DRILL_UNPRIVILEGED_CHECK:-1}"

fail() { printf 'restore drill refused: %s\n' "$1" >&2; exit 1; }
log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }

cleanup() {
  if [ "${KEEP_SCRATCH:-0}" = "1" ]; then
    return 0
  fi
  if [ -d "$PGDATA" ] && [ -f "${PGDATA}/postmaster.pid" ]; then
    pg_ctl -D "$PGDATA" -m fast stop >/dev/null 2>&1 || true
  fi
  case "$PGDATA" in
    "${RESTORE_DRILL_SCRATCH_ROOT}"/*) rm -rf "$PGDATA" ;;
  esac
  if [ -n "$GARAGE_PID" ] && kill -0 "$GARAGE_PID" 2>/dev/null; then
    kill "$GARAGE_PID" 2>/dev/null || true
    wait "$GARAGE_PID" 2>/dev/null || true
  fi
  case "$GARAGE_RESTORE_DIR" in
    /) ;;
    "") ;;
    *) rm -rf "$GARAGE_RESTORE_DIR" ;;
  esac
}
trap cleanup EXIT

require_unprivileged() {
  if [ "$RESTORE_DRILL_UNPRIVILEGED_CHECK" = "1" ] && [ "$(id -u)" = "0" ]; then
    fail "must run as an unprivileged user (pg_ctl refuses root)"
  fi
}

require_tools() {
  local tool
  for tool in wal-g restic psql pg_ctl aws garage curl; do
    command -v "$tool" >/dev/null 2>&1 || fail "required tool is missing on PATH: ${tool}"
  done
}

require_drill_env() {
  : "${WALG_S3_PREFIX:?restore drill refused: WALG_S3_PREFIX is required}"
  case "$WALG_S3_PREFIX" in
    *garage:3900*|*garage-tls:3900*)
      fail "WALG_S3_PREFIX must point to the offsite WAL mirror, not the local Garage cluster"
      ;;
  esac
  : "${RESTORE_DRILL_TARGET_TIME:?restore drill refused: RESTORE_DRILL_TARGET_TIME is required}"
  : "${GARAGE_RPC_SECRET_FILE:?restore drill refused: GARAGE_RPC_SECRET_FILE is required}"
  : "${GARAGE_ADMIN_TOKEN_FILE:?restore drill refused: GARAGE_ADMIN_TOKEN_FILE is required}"
  [ -r "$GARAGE_RPC_SECRET_FILE" ] || fail "GARAGE_RPC_SECRET_FILE is not readable"
  [ -r "$GARAGE_ADMIN_TOKEN_FILE" ] || fail "GARAGE_ADMIN_TOKEN_FILE is not readable"
  case "$PGDATA" in
    "${RESTORE_DRILL_SCRATCH_ROOT}"/*) ;;
    *) fail "PGDATA must be under RESTORE_DRILL_SCRATCH_ROOT (${RESTORE_DRILL_SCRATCH_ROOT})" ;;
  esac
}

require_gates() {
  [ "${RESTORE_DRILL_ISOLATED_HOST:-0}" = "1" ] \
    || fail "must run on the isolated verifier host (set RESTORE_DRILL_ISOLATED_HOST=1)"
  [ "${RESTORE_DRILL_UNLOCKED:-0}" = "1" ] \
    || fail "operator-unlocked offline key is required (set RESTORE_DRILL_UNLOCKED=1 after unlocking the offline key)"
  : "${RESTORE_DRILL_OFFLINE_KEY_FILE:?restore drill refused: RESTORE_DRILL_OFFLINE_KEY_FILE is required}"
  [ -r "$RESTORE_DRILL_OFFLINE_KEY_FILE" ] \
    || fail "offline key file is not readable: ${RESTORE_DRILL_OFFLINE_KEY_FILE}"
  grep -q 'BEGIN PGP PRIVATE KEY BLOCK' "$RESTORE_DRILL_OFFLINE_KEY_FILE" \
    || fail "offline key file is not a PGP private key"
  : "${RESTIC_PASSWORD_FILE:?restore drill refused: RESTIC_PASSWORD_FILE is required}"
  [ -r "$RESTIC_PASSWORD_FILE" ] && [ -s "$RESTIC_PASSWORD_FILE" ] \
    || fail "restic password file is not readable or is empty"
  case "$RESTORE_DRILL_OFFLINE_KEY_FILE" in
    *public*) fail "the offline private key must not be the public key file" ;;
  esac
}

check_host_is_not_production() {
  if [ "${DEPLOYMENT_ENV:-production}" = "production" ]; then
    fail "the restore drill must not run in the production deployment"
  fi
}

prepare_scratch() {
  : "${PGDATA:?restore drill requires a scratch PGDATA}"
  case "$PGDATA" in
    "${RESTORE_DRILL_SCRATCH_ROOT}"/*) ;;
    *) fail "PGDATA must be under RESTORE_DRILL_SCRATCH_ROOT (${RESTORE_DRILL_SCRATCH_ROOT})" ;;
  esac
  if [ -e "$PGDATA" ] && [ -n "$(ls -A "$PGDATA" 2>/dev/null)" ]; then
    fail "refusing a non-empty PGDATA (${PGDATA})"
  fi
  mkdir -p "$PGDATA"
}

run_pitr_restore() {
  : "${WALG_S3_PREFIX:?restore drill requires WALG_S3_PREFIX (offsite WAL-G prefix)}"
  : "${RESTORE_DRILL_TARGET_TIME:?restore drill requires RESTORE_DRILL_TARGET_TIME (RFC3339 or 'latest')}"
  prepare_scratch
  local started finished elapsed replay_conf
  started="$(date +%s)"

  export WALG_PGP_KEY_PATH="$RESTORE_DRILL_OFFLINE_KEY_FILE"
  log "PITR: fetching base backup with the operator-unlocked offline key"
  timeout "$RTO_DEADLINE_SECONDS" wal-g backup-fetch "$PGDATA" LATEST

  replay_conf="${PGDATA}/postgresql.auto.conf"
  {
    printf "restore_command = 'wal-g wal-fetch %%f %%p'\n"
    if [ "$RESTORE_DRILL_TARGET_TIME" != "latest" ]; then
      printf "recovery_target_time = '%s'\n" "$RESTORE_DRILL_TARGET_TIME"
    fi
    printf "recovery_target_action = 'promote'\n"
    printf "hot_standby = 'off'\n"
  } >> "$replay_conf"
  touch "${PGDATA}/recovery.signal"

  log "PITR: starting restored server and replaying WAL to target ${RESTORE_DRILL_TARGET_TIME}"
  pg_ctl -D "$PGDATA" -w -t "$RTO_DEADLINE_SECONDS" start \
    -o "-c config_file=${PGDATA}/postgresql.conf -p ${PGPORT:-5432}"

  local in_recovery="t" waited=0
  while [ "$waited" -lt "$RTO_DEADLINE_SECONDS" ]; do
    in_recovery="$(psql -X -A -t -h "${PGHOST:-127.0.0.1}" -p "${PGPORT:-5432}" -c 'SELECT pg_is_in_recovery();' 2>/dev/null || echo t)"
    if [ "$in_recovery" = "f" ]; then
      break
    fi
    sleep 1
    waited=$((waited + 1))
  done
  if [ "$in_recovery" != "f" ]; then
    fail "PITR did not finish WAL replay and promote within ${RTO_DEADLINE_SECONDS}s"
  fi

  finished="$(date +%s)"
  elapsed=$((finished - started))
  if [ "$elapsed" -gt "$RTO_DEADLINE_SECONDS" ]; then
    fail "RTO exceeded: restore took ${elapsed}s > ${RTO_DEADLINE_SECONDS}s"
  fi
  export PGHOST="${PGHOST:-127.0.0.1}" PGPORT="${PGPORT:-5432}"
  log "PITR target ${RESTORE_DRILL_TARGET_TIME} replayed; RTO measured ${elapsed}s (budget ${RTO_DEADLINE_SECONDS}s)"
}

verify_logical_databases() {
  local db
  for db in "${LOGICAL_DATABASES[@]}"; do
    local present
    present="$(psql -X -A -t -d "$db" -c "SELECT 1")"
    [ "$present" = "1" ] || { echo "restore drill FAILED: logical database ${db} is missing" >&2; return 1; }
    log "logical database restored: ${db}"
  done
}

verify_audit_chain() {
  local broken
  broken="$(psql -X -A -t -d cms_control -c \
    "WITH ordered AS (SELECT prev_hash, lag(entry_hash) OVER (ORDER BY seq) AS expected FROM audit.audit_log) SELECT count(*) FROM ordered WHERE expected IS NOT NULL AND prev_hash <> expected;")"
  if [ "$broken" != "0" ]; then
    echo "restore drill FAILED: audit.audit_log hash chain has ${broken} broken link(s)" >&2
    return 1
  fi
  log "audit.audit_log hash chain intact"
}

verify_closed_accounts() {
  local closed_ids resurrected=0
  closed_ids="$(psql -X -A -t -d cms_auth -c \
    "SELECT string_agg(quote_literal(id::text), ',') FROM principals WHERE status = 'closed';")"
  if [ -n "$closed_ids" ]; then
    resurrected="$(psql -X -A -t -d cms_submission -c \
      "SELECT count(*) FROM submissions WHERE principal_id IN (${closed_ids});")"
  fi
  if [ "$resurrected" != "0" ]; then
    echo "restore drill FAILED: ${resurrected} submission(s) of closed accounts survive" >&2
    return 1
  fi
  log "closed account submissions resurrected: 0"
}

fetch_object_sha256() {
  local uri="$1"
  aws --endpoint-url "${RESTORE_DRILL_S3_ENDPOINT:-http://127.0.0.1:3900}" \
    --region "${RESTORE_DRILL_S3_REGION:-us-east-1}" s3 cp "$uri" - 2>/dev/null \
    | sha256sum | awk '{print $1}'
}

check_manifest() {
  local manifest="$1" failures=0 total=0 bucket key expected actual
  [ -r "$manifest" ] || { echo "restore drill FAILED: manifest is not readable: ${manifest}" >&2; return 1; }
  while read -r bucket key expected; do
    [ -n "$bucket" ] || continue
    total=$((total + 1))
    actual="$(fetch_object_sha256 "s3://${bucket}/${key}" || true)"
    if [ "$actual" != "$expected" ]; then
      printf 'restore drill FAILED: %s/%s sha256 %s != %s\n' "$bucket" "$key" "$actual" "$expected" >&2
      failures=$((failures + 1))
    fi
  done < "$manifest"
  if [ "$failures" != "0" ]; then
    return 1
  fi
  log "Garage S3 hash manifest verified: ${total}/${total} objects match source_sha256"
}

start_restored_garage() {
  local restored_data="${GARAGE_RESTORE_DIR}${GARAGE_DATA_DIR}"
  local restored_meta="${GARAGE_RESTORE_DIR}${GARAGE_META_DIR}"
  : "${GARAGE_RPC_SECRET_FILE:?restore drill requires GARAGE_RPC_SECRET_FILE for the restored garage}"
  : "${GARAGE_ADMIN_TOKEN_FILE:?restore drill requires GARAGE_ADMIN_TOKEN_FILE for the restored garage}"
  local cfg="${GARAGE_RESTORE_DIR}/garage-restore.toml"
  cat > "$cfg" <<EOF
metadata_dir = "${restored_meta}"
data_dir = "${restored_data}"
db_engine = "sqlite"
replication_factor = 1
consistency_mode = "consistent"
rpc_bind_addr = "127.0.0.1:3901"
rpc_public_addr = "127.0.0.1:3901"
rpc_secret_file = "${GARAGE_RPC_SECRET_FILE}"
[s3_api]
s3_region = "us-east-1"
api_bind_addr = "127.0.0.1:3900"
root_domain = ".s3.cms-learn.internal"
[admin]
api_bind_addr = "127.0.0.1:3903"
admin_token_file = "${GARAGE_ADMIN_TOKEN_FILE}"
EOF
  garage -c "$cfg" server > "${GARAGE_RESTORE_DIR}/garage.log" 2>&1 &
  GARAGE_PID=$!
  local waited=0
  while [ "$waited" -lt 60 ]; do
    if curl -fsS http://127.0.0.1:3903/health >/dev/null 2>&1; then
      log "restored Garage server is up on 127.0.0.1:3900"
      return 0
    fi
    sleep 1
    waited=$((waited + 1))
  done
  echo "restore drill FAILED: restored Garage server did not become healthy" >&2
  return 1
}

verify_garage_objects() {
  timeout "$RTO_DEADLINE_SECONDS" restic restore latest --target "$GARAGE_RESTORE_DIR" --tag garage-s3
  local restored_data="${GARAGE_RESTORE_DIR}${GARAGE_DATA_DIR}"
  local restored_meta="${GARAGE_RESTORE_DIR}${GARAGE_META_DIR}"
  local restored_snapshots="${GARAGE_RESTORE_DIR}${GARAGE_SNAPSHOTS_DIR}"
  [ -d "$restored_data" ] || { echo "restore drill FAILED: Garage data tree missing from restore" >&2; return 1; }
  [ -d "$restored_meta" ] || { echo "restore drill FAILED: garage-meta tree missing from restore" >&2; return 1; }
  [ -d "$restored_snapshots" ] && [ -n "$(ls -A "$restored_snapshots" 2>/dev/null)" ] \
    || { echo "restore drill FAILED: garage snapshot directory missing or empty in restore" >&2; return 1; }

  start_restored_garage || return 1
  local manifest="${GARAGE_RESTORE_DIR}/submission-manifest.txt"
  psql -X -A -t -F ' ' -d cms_submission -c \
    "SELECT source_bucket, source_key, source_sha256 FROM submissions ORDER BY id;" > "$manifest"
  check_manifest "$manifest" || return 1
  log "Garage SHA-256 consistency verified against S3 fetch (data + garage-meta + snapshots)"
}

if [ "${1:-}" = "--preflight" ]; then
  require_unprivileged
  require_gates
  require_tools
  require_drill_env
  printf 'restore drill preflight: OK (isolated verifier host, operator-unlocked offline key, tools and env present)\n'
  exit 0
fi

if [ "${1:-}" = "--check-manifest" ]; then
  require_unprivileged
  [ -n "${2:-}" ] || fail "--check-manifest requires a manifest file"
  check_manifest "$2"
  exit 0
fi

require_unprivileged
require_gates
require_tools
require_drill_env
check_host_is_not_production
run_pitr_restore
log "verifying restored data"
verify_logical_databases
verify_audit_chain
verify_closed_accounts
verify_garage_objects
log "restore drill PASSED"
