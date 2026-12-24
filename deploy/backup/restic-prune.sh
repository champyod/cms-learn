#!/usr/bin/env bash
# Offline restic maintenance: retention and prune run ONLY on the isolated verifier/offline host
# with admin repository credentials that do not exist on the production or backup host.
set -euo pipefail

fail() { printf 'restic-prune refused: %s\n' "$1" >&2; exit 1; }
log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }

[ "${OFFLINE_MAINTENANCE:-0}" = "1" ] || fail "runs only on the offline maintenance host (set OFFLINE_MAINTENANCE=1)"
[ "${DEPLOYMENT_ENV:-production}" != "production" ] || fail "must not run in the production deployment"
[ "${RESTORE_DRILL_ISOLATED_HOST:-0}" = "1" ] || fail "must run on the isolated host (set RESTORE_DRILL_ISOLATED_HOST=1)"
: "${RESTIC_ADMIN_REPOSITORY:?RESTIC_ADMIN_REPOSITORY is required (admin repository URL)}"
: "${RESTIC_PASSWORD_FILE:?RESTIC_PASSWORD_FILE is required (offline repository password)}"
: "${OFFSITE_ADMIN_ACCESS_KEY_FILE:?OFFSITE_ADMIN_ACCESS_KEY_FILE is required}"
: "${OFFSITE_ADMIN_SECRET_KEY_FILE:?OFFSITE_ADMIN_SECRET_KEY_FILE is required}"

case "$RESTIC_ADMIN_REPOSITORY" in
  *garage:3900*) fail "RESTIC_ADMIN_REPOSITORY must be distinct from the Garage cluster" ;;
esac

env -u AWS_ENDPOINT -u AWS_ENDPOINT_URL -u AWS_SESSION_TOKEN \
  RESTIC_REPOSITORY="$RESTIC_ADMIN_REPOSITORY" \
  AWS_ACCESS_KEY_ID="$(cat "$OFFSITE_ADMIN_ACCESS_KEY_FILE")" \
  AWS_SECRET_ACCESS_KEY="$(cat "$OFFSITE_ADMIN_SECRET_KEY_FILE")" \
  restic forget --tag garage-s3 --keep-daily 30 --keep-monthly 3 --prune
log "offline restic prune complete (30 daily / 3 monthly)"
