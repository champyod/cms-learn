#!/usr/bin/env bash
# Backup driver (ADR 0085, ADR 0090).
#
# Continuous loops:
#   - WAL mirror: mirrors PGP-encrypted WAL segments from the local spool offsite every 1-5 min
#     (default 180s), keeping RPO <= 5 min even during local Garage outages.
#   - Garage restic: snapshots Garage data + meta offsite every 15-30 min (default 1200s).
#
# Daily ordering (ADR 0085): the Garage object-store snapshot (data + metadata) completes BEFORE
# the PostgreSQL base backup, so a restored database row never references a missing SHA-256 blob.
# Single-flight: one daily run at a time via flock; success/failure markers make health.sh fail fast.
set -euo pipefail

: "${DATABASE_URL:?DATABASE_URL is required}"
: "${WALG_PGP_KEY_PATH:?WALG_PGP_KEY_PATH is required (PGP public key only)}"
: "${RESTIC_REPOSITORY:?RESTIC_REPOSITORY is required (offsite target)}"
: "${RESTIC_PASSWORD_FILE:?RESTIC_PASSWORD_FILE is required}"

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BACKUP_DIR="${BACKUP_DIR:-/backups}"
LOCK_FILE="${BACKUP_DIR}/backup.lock"
RUN_AT="${BACKUP_AT:-02:30}"
PITR_RETENTION_DAYS="${PITR_RETENTION_DAYS:-30}"
MONTHLY_RETENTION_DAYS="${MONTHLY_RETENTION_DAYS:-90}"
RETRY_SECONDS="${BACKUP_RETRY_SECONDS:-900}"
WAL_MIRROR_INTERVAL_SECONDS="${WAL_MIRROR_INTERVAL_SECONDS:-180}"
GARAGE_RESTIC_INTERVAL_SECONDS="${GARAGE_RESTIC_INTERVAL_SECONDS:-1200}"

if [ "$WAL_MIRROR_INTERVAL_SECONDS" -lt 60 ] || [ "$WAL_MIRROR_INTERVAL_SECONDS" -gt 300 ]; then
  printf 'backup: WAL_MIRROR_INTERVAL_SECONDS (%s) must be in 60..300 (1-5 min)\n' "$WAL_MIRROR_INTERVAL_SECONDS" >&2
  exit 1
fi
if [ "$GARAGE_RESTIC_INTERVAL_SECONDS" -lt 900 ] || [ "$GARAGE_RESTIC_INTERVAL_SECONDS" -gt 1800 ]; then
  printf 'backup: GARAGE_RESTIC_INTERVAL_SECONDS (%s) must be in 900..1800 (15-30 min)\n' "$GARAGE_RESTIC_INTERVAL_SECONDS" >&2
  exit 1
fi

log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }

mark_success() {
  local stamp
  stamp="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  printf '%s\n' "$stamp" > "${BACKUP_DIR}/last-success"
  rm -f "${BACKUP_DIR}/last-failure"
}

mark_failure() {
  printf '%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "${BACKUP_DIR}/last-failure"
}

mark_wal_mirror_success() {
  printf '%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "${BACKUP_DIR}/last-wal-mirror"
  rm -f "${BACKUP_DIR}/last-wal-mirror-failure"
}

mark_wal_mirror_failure() {
  printf '%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "${BACKUP_DIR}/last-wal-mirror-failure"
}

take_backup() {
  local oneshot="${1:-0}"
  mkdir -p "$BACKUP_DIR"
  (
    if ! flock -n 9; then
      if [ "$oneshot" = "1" ]; then
        log "FAILED: another backup run holds the single-flight lock"
        exit 1
      fi
      log "another backup run holds the single-flight lock; skipping"
      exit 0
    fi

    log "1/2 Garage S3 snapshot (restic, encrypted, offsite: data + meta snapshot)"
    if ! bash "${HERE}/restic-garage.sh"; then
      mark_failure
      log "FAILED: Garage restic snapshot"
      exit 1
    fi

    local month marker="${BACKUP_DIR}/last-monthly" run_monthly=0
    month="$(date -u +%Y-%m)"
    if [ ! -f "$marker" ] || [ "$(cat "$marker")" != "$month" ]; then
      run_monthly=1
    fi
    log "2/2 PostgreSQL base backup (WAL-G, PGP public key; monthly=${run_monthly})"
    if ! PITR_RETENTION_DAYS="$PITR_RETENTION_DAYS" MONTHLY_RETENTION_DAYS="$MONTHLY_RETENTION_DAYS" \
        RUN_MONTHLY="$run_monthly" bash "${HERE}/wal-g-basebackup.sh"; then
      mark_failure
      log "FAILED: WAL-G base backup"
      exit 1
    fi
    if [ "$run_monthly" = "1" ]; then
      printf '%s\n' "$month" > "$marker"
      log "monthly archive month ${month} recorded"
    fi
    mark_success
    log "backup pass complete: retention ${PITR_RETENTION_DAYS}d PITR / ${MONTHLY_RETENTION_DAYS}d monthly"
  ) 9>"$LOCK_FILE"
}

run_wal_mirror_loop() {
  while true; do
    if bash "${HERE}/wal-mirror.sh"; then
      mark_wal_mirror_success
    else
      mark_wal_mirror_failure
      log "FAILED: continuous WAL mirror pass"
    fi
    sleep "$WAL_MIRROR_INTERVAL_SECONDS"
  done
}

run_garage_restic_loop() {
  while true; do
    sleep "$GARAGE_RESTIC_INTERVAL_SECONDS"
    (
      if ! flock -n 9; then
        exit 0
      fi
      if bash "${HERE}/restic-garage.sh"; then
        printf '%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "${BACKUP_DIR}/last-restic-success"
      else
        mark_failure
        log "FAILED: periodic Garage restic snapshot"
      fi
    ) 9>"$LOCK_FILE"
  done
}

seconds_until_next_run() {
  local now_s target target_s
  now_s="$(date -u +%s)"
  target="$(date -u +%Y-%m-%d)T${RUN_AT}:00Z"
  target_s="$(date -u -d "$target" +%s)"
  if [ "$target_s" -le "$now_s" ]; then
    target_s=$((target_s + 86400))
  fi
  echo $((target_s - now_s))
}

log "backup sidecar up - daily ${RUN_AT}Z, WAL mirror ${WAL_MIRROR_INTERVAL_SECONDS}s, Garage restic ${GARAGE_RESTIC_INTERVAL_SECONDS}s"
if [ "${BACKUP_DEFERRED:-0}" = "1" ]; then
  log "backup is deferred: offsite S3 and PGP key are not configured yet"
  if [ "${BACKUP_ONCE:-0}" = "1" ]; then
    exit 0
  fi
  while true; do
    sleep 3600
  done
fi
if [ "${BACKUP_ONCE:-0}" = "1" ]; then
  if take_backup 1; then
    exit 0
  fi
  mark_failure
  log "FAILED: backup pass returned non-zero"
  exit 1
fi

mkdir -p "$BACKUP_DIR"
WAL_PID=""
RESTIC_PID=""
cleanup_loops() {
  [ -n "$WAL_PID" ] && kill "$WAL_PID" 2>/dev/null || true
  [ -n "$RESTIC_PID" ] && kill "$RESTIC_PID" 2>/dev/null || true
}
trap cleanup_loops EXIT TERM INT

run_wal_mirror_loop &
WAL_PID=$!
run_garage_restic_loop &
RESTIC_PID=$!

while true; do
  sleep "$(seconds_until_next_run)"
  if take_backup; then
    log "run complete"
  else
    mark_failure
    log "FAILED: run returned non-zero; retrying in ${RETRY_SECONDS}s"
    sleep "$RETRY_SECONDS"
  fi
done
