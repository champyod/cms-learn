#!/usr/bin/env bash
# Health signal for the backup sidecar: scheduler alive, newest backup fresh, WAL mirror fresh,
# and no newer failure.
set -eu

BACKUP_DIR="${BACKUP_DIR:-/backups}"
MAX_AGE_HOURS="${BACKUP_MAX_AGE_HOURS:-36}"
WAL_MIRROR_MAX_AGE_SECONDS="${WAL_MIRROR_MAX_AGE_SECONDS:-600}"

pgrep -f '/usr/local/bin/run.sh' >/dev/null 2>&1 || {
  echo "run.sh is not running"
  exit 1
}

if [ -f "${BACKUP_DIR}/last-failure" ]; then
  if [ ! -f "${BACKUP_DIR}/last-success" ] || [ "${BACKUP_DIR}/last-failure" -nt "${BACKUP_DIR}/last-success" ]; then
    echo "last backup attempt failed at $(cat "${BACKUP_DIR}/last-failure")"
    exit 1
  fi
fi

if [ -f "${BACKUP_DIR}/last-wal-mirror-failure" ]; then
  if [ ! -f "${BACKUP_DIR}/last-wal-mirror" ] || [ "${BACKUP_DIR}/last-wal-mirror-failure" -nt "${BACKUP_DIR}/last-wal-mirror" ]; then
    echo "last WAL mirror attempt failed at $(cat "${BACKUP_DIR}/last-wal-mirror-failure")"
    exit 1
  fi
fi

if [ -f "${BACKUP_DIR}/last-wal-mirror" ]; then
  wal_age_seconds=$(( $(date +%s) - $(date -r "${BACKUP_DIR}/last-wal-mirror" +%s) ))
  if [ "$wal_age_seconds" -ge "$WAL_MIRROR_MAX_AGE_SECONDS" ]; then
    echo "last successful WAL mirror is ${wal_age_seconds}s old (limit ${WAL_MIRROR_MAX_AGE_SECONDS}s)"
    exit 1
  fi
fi

if [ ! -f "${BACKUP_DIR}/last-success" ]; then
  echo "no successful backup yet (fresh install)"
  exit 0
fi

age_hours=$(( ( $(date +%s) - $(date -r "${BACKUP_DIR}/last-success" +%s) ) / 3600 ))
if [ "$age_hours" -ge "$MAX_AGE_HOURS" ]; then
  echo "last successful backup is ${age_hours}h old (limit ${MAX_AGE_HOURS}h)"
  exit 1
fi
echo "last successful backup ${age_hours}h old: $(cat "${BACKUP_DIR}/last-success")"
exit 0
