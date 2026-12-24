#!/usr/bin/env bash
# Daily WAL-G PostgreSQL base backup with PGP public-key encryption (ADR 0085).
# The production and backup hosts hold only the public key; the private key stays offline.
set -euo pipefail

: "${WALG_S3_PREFIX:?WALG_S3_PREFIX is required}"
: "${WALG_PGP_KEY_PATH:?WALG_PGP_KEY_PATH is required (public key only)}"
PGDATA="${PGDATA:-/var/lib/postgresql/data/pgdata}"
PITR_RETENTION_DAYS="${PITR_RETENTION_DAYS:-30}"
MONTHLY_RETENTION_DAYS="${MONTHLY_RETENTION_DAYS:-90}"

case "$WALG_PGP_KEY_PATH" in
  *public*|*pub*) ;;
  *)
    echo "wal-g-basebackup: refusing: production host must use the PGP public key only (${WALG_PGP_KEY_PATH})" >&2
    exit 1
    ;;
esac
if compgen -G "/run/secrets/*private*" >/dev/null 2>&1; then
  echo "wal-g-basebackup: refusing: private key material is mounted on the production host" >&2
  exit 1
fi

[ -d "$PGDATA" ] || { echo "wal-g-basebackup: PGDATA not found: ${PGDATA}" >&2; exit 1; }

wal-g backup-push "$PGDATA"
# 30-day PITR window; monthly archives are kept 90 days.
# Retention is time-based on the backup/WAL timestamps, never a count of base backups.
PITR_CUTOFF="$(date -u -d "${PITR_RETENTION_DAYS} days ago" +%Y-%m-%dT%H:%M:%SZ)"
wal-g delete before FIND_FULL "$PITR_CUTOFF" --confirm

if [ -n "${WALG_MONTHLY_S3_PREFIX:-}" ]; then
  MONTHLY_CUTOFF="$(date -u -d "${MONTHLY_RETENTION_DAYS} days ago" +%Y-%m-%dT%H:%M:%SZ)"
  # RUN_MONTHLY is set by run.sh when last-monthly does not yet name the current month, so a
  # missed first-of-month window catches up on the next run instead of skipping a month.
  if [ "${RUN_MONTHLY:-0}" = "1" ]; then
    WALG_S3_PREFIX="$WALG_MONTHLY_S3_PREFIX" wal-g backup-push "$PGDATA"
  fi
  WALG_S3_PREFIX="$WALG_MONTHLY_S3_PREFIX" wal-g delete before FIND_FULL "$MONTHLY_CUTOFF" --confirm
fi
