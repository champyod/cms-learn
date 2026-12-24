#!/usr/bin/env bash
# Daily backup driver.
#
# Ordering (ADR 0085): the Garage object-store snapshot (data + metadata) completes BEFORE the
# PostgreSQL base backup, so a restored database row never references a missing SHA-256 blob.
# WAL archiving itself runs continuously from the database container through `archive_command`.
# Single-flight: one run at a time via flock; success/failure markers make health.sh fail fast.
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

log "backup sidecar up - schedule ${RUN_AT}Z"
if [ "${BACKUP_ONCE:-0}" = "1" ]; then
  if take_backup 1; then
    exit 0
  fi
  mark_failure
  log "FAILED: backup pass returned non-zero"
  exit 1
fi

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
