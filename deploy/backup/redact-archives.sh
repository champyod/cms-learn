#!/usr/bin/env bash
# Redact closed learner accounts from the backup archives that were written before the close.
#
# close_account (api/src/admin_actions.cpp) NULLs a closed learner's email and email_verified_at on the
# live row and deletes its submissions; an archive taken before the close still holds them. This step
# rewrites every archive in BACKUP_DIR: decrypt into a scratch database, blank the identifying columns
# for every closed account, delete those accounts' submissions, dump the scratch database again with the
# same options run.sh uses, validate the age header, and replace the archive. A second run over an
# already-redacted archive logs unchanged and leaves the archive as is.
set -euo pipefail

: "${DATABASE_URL:?DATABASE_URL is required}"
: "${AGE_PUBLIC_KEY:?AGE_PUBLIC_KEY is required — the rewritten dump must stay encrypted}"
: "${AGE_KEY_FILE:?AGE_KEY_FILE is required — the archive is decrypted to be rewritten}"

BACKUP_DIR="${BACKUP_DIR:-/backups}"
SCRATCH_DB="${SCRATCH_DB:-cms_learn_redact_check}"

log() { printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }

live_db="${DATABASE_URL##*/}"
live_db="${live_db%%\?*}"
admin_url="${DATABASE_URL%/*}/postgres"

if [ "$SCRATCH_DB" = "$live_db" ]; then
  log "refusing: scratch database name equals the live database name (${live_db})"
  exit 1
fi

missing=()
command -v age >/dev/null 2>&1 || missing+=("the decrypt tool age is not installed — install the age package (age and age-keygen)")
command -v pg_restore >/dev/null 2>&1 || missing+=("pg_restore is not installed — install the PostgreSQL client tools")
command -v pg_dump >/dev/null 2>&1 || missing+=("pg_dump is not installed — install the PostgreSQL client tools")
command -v psql >/dev/null 2>&1 || missing+=("psql is not installed — install the PostgreSQL client tools")
if [ "${#missing[@]}" -gt 0 ]; then
  printf 'redact-archives REFUSED: missing:\n' >&2
  for item in "${missing[@]}"; do
    printf '  - %s\n' "$item" >&2
  done
  exit 2
fi

shopt -s nullglob
archives=("$BACKUP_DIR"/cms-learn-*.dump.age)
shopt -u nullglob

if [ "${#archives[@]}" -eq 0 ]; then
  log "no archive found in ${BACKUP_DIR}"
  exit 0
fi

admin_psql() { psql -X -q -v ON_ERROR_STOP=1 "$admin_url" "$@"; }

cleanup() {
  admin_psql -c "DROP DATABASE IF EXISTS ${SCRATCH_DB};" >/dev/null 2>&1 || true
}
trap cleanup EXIT

for archive in "${archives[@]}"; do
  tmp="${archive}.redact"
  url="${DATABASE_URL%/*}/${SCRATCH_DB}"
  cleanup
  admin_psql -c "CREATE DATABASE ${SCRATCH_DB};" >/dev/null
  log "archive: $(basename "$archive") ($(du -h "$archive" | cut -f1))"

  if ! age --decrypt --identity "$AGE_KEY_FILE" "$archive" \
        | pg_restore --no-owner --clean --if-exists --exit-on-error --dbname "$url"; then
    log "FAILED: restore returned non-zero for $(basename "$archive")"
    exit 1
  fi

  before="$(psql -X -q -A -t -v ON_ERROR_STOP=1 "$url" -c \
    "SELECT count(*) FROM learner_accounts WHERE status = 'closed' AND (email IS NOT NULL OR email_verified_at IS NOT NULL);")"
  psql -X -q -v ON_ERROR_STOP=1 "$url" -c \
    "UPDATE learner_accounts SET email = NULL, email_verified_at = NULL WHERE status = 'closed' AND (email IS NOT NULL OR email_verified_at IS NOT NULL);" >/dev/null
  submissions_before="$(psql -X -q -A -t -v ON_ERROR_STOP=1 "$url" -c \
    "SELECT count(*) FROM submissions WHERE account_id IN (SELECT id FROM learner_accounts WHERE status = 'closed');")"
  psql -X -q -v ON_ERROR_STOP=1 "$url" -c \
    "DELETE FROM submissions WHERE account_id IN (SELECT id FROM learner_accounts WHERE status = 'closed');" >/dev/null
  after="$(psql -X -q -A -t -v ON_ERROR_STOP=1 "$url" -c \
    "SELECT count(*) FROM learner_accounts WHERE status = 'closed' AND (email IS NOT NULL OR email_verified_at IS NOT NULL);")"
  submissions_after="$(psql -X -q -A -t -v ON_ERROR_STOP=1 "$url" -c \
    "SELECT count(*) FROM submissions WHERE account_id IN (SELECT id FROM learner_accounts WHERE status = 'closed');")"
  if [ "$after" != "0" ]; then
    log "FAILED: ${after} closed account(s) still hold an identifier after the update in $(basename "$archive")"
    exit 1
  fi
  if [ "$submissions_after" != "0" ]; then
    log "FAILED: ${submissions_after} submission(s) of closed account(s) survive after the deletion in $(basename "$archive")"
    exit 1
  fi

  if [ "$before" = "0" ] && [ "$submissions_before" = "0" ]; then
    rm -f "$tmp"
    log "unchanged: $(basename "$archive") — closed accounts with an identifier: 0, submissions: 0"
    continue
  fi

  if ! pg_dump --format=custom --no-owner --compress=9 "$url" \
        | age --recipient "$AGE_PUBLIC_KEY" --output "$tmp"; then
    rm -f "$tmp"
    log "FAILED: pg_dump or encryption returned non-zero for $(basename "$archive")"
    exit 1
  fi

  if [ ! -s "$tmp" ] || [ "$(head -c 21 "$tmp")" != "age-encryption.org/v1" ]; then
    rm -f "$tmp"
    log "FAILED: output is not a non-empty age file for $(basename "$archive")"
    exit 1
  fi

  mv "$tmp" "$archive"
  log "redacted: $(basename "$archive") — closed accounts cleaned: ${before}, submissions deleted: ${submissions_before}"
done

log "redaction pass complete — ${#archives[@]} archive(s) scanned"
