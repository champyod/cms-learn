#!/usr/bin/env bash
# The restore gate: an encrypted archive is restored into a scratch database, and what came back is asserted.
#
# The hand-run drill (deploy/backup/restore-drill.sh) turns a dump into evidence; this gate runs it with the
# operator's environment and then reads the result rather than trusting an exit code: the tables restored, the
# settings rows the api role can read, the scratch database dropped again, and the live database unchanged.
#
# It refuses by name, once, when a prerequisite is absent — the decrypt tool, the age private key, the
# PostgreSQL restore tools, the role credentials the dump names, the live server address, or an encrypted
# archive — and it refuses a scratch name equal to the live one, the rule the drill's header keeps.
#
# The operator supplies the same environment the drill documents: DATABASE_URL (the live server address),
# AGE_KEY_FILE, BACKUP_DIR, SECRETS_DIR and ROLES_SQL. Nothing here decrypts with a fake key or restores an
# unencrypted dump to avoid the tool.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
backup_dir="${BACKUP_DIR:-$repo/deploy/backup}"
key="${AGE_KEY_FILE:-}"
live_url="${DATABASE_URL:-}"
scratch="${SCRATCH_DB:-cms_learn_restore_check}"
secrets="${SECRETS_DIR:-$repo/deploy/secrets}"
roles_sql="${ROLES_SQL:-$repo/deploy/roles.sql}"

refuse() { printf 'restore gate REFUSED: %s\n' "$*" >&2; exit 2; }
fail() { printf 'restore gate FAILED: %s\n' "$*" >&2; exit 1; }

# The live name is read before anything else: a drill that targets the live database is refused at once,
# which is the rule the drill's own header enforces and the case that proves it plants.
live_db=""
if [ -n "$live_url" ]; then
  live_db="${live_url##*/}"
  live_db="${live_db%%\?*}"
fi
if [ -n "$live_db" ] && [ "$scratch" = "$live_db" ]; then
  refuse "the scratch database name equals the live database name (${live_db}) — choose another SCRATCH_DB; the drill must never restore over the live database"
fi

missing=()
command -v age >/dev/null 2>&1 || missing+=("the decrypt tool age is not installed — install the age package (age and age-keygen)")
command -v pg_restore >/dev/null 2>&1 || missing+=("pg_restore is not installed — install the PostgreSQL client tools")
command -v pg_dump >/dev/null 2>&1 || missing+=("pg_dump is not installed — install the PostgreSQL client tools")
command -v psql >/dev/null 2>&1 || missing+=("psql is not installed — install the PostgreSQL client tools")
if [ -z "$key" ]; then
  missing+=("the age private key path is not set — export AGE_KEY_FILE=/path/to/cms-learn-backup.key (mount it read-only)")
elif [ ! -f "$key" ]; then
  missing+=("the age private key at ${key} does not exist — mount the key read-only and set AGE_KEY_FILE to it")
fi
[ -n "$live_url" ] || missing+=("the live database address is not set — export DATABASE_URL (the drill reads only its server address)")
[ -f "$roles_sql" ] || missing+=("the roles SQL at ${roles_sql} is missing — set ROLES_SQL to the deployment's roles.sql")
credentials_missing=0
for service in api generator certifier judge bank backup; do
  [ -r "${secrets}/${service}.pgpass" ] || credentials_missing=1
done
[ "$credentials_missing" -eq 0 ] ||
  missing+=("the role credentials the dump names are missing — ${secrets}/<service>.pgpass (run make first-run on the deployment, or set SECRETS_DIR to the directory that holds them)")
archive="$(find "$backup_dir" -name 'cms-learn-*.dump.age' -type f -print0 2>/dev/null | sort -z | tail -z -n1 | tr -d '\0')"
if [ -z "$archive" ] || [ ! -f "$archive" ]; then
  missing+=("no encrypted archive in ${backup_dir} — run deploy/backup/run.sh with BACKUP_DIR=${backup_dir}, or mount the archive directory")
fi

if [ "${#missing[@]}" -gt 0 ]; then
  printf 'restore gate REFUSED: the drill needs:\n' >&2
  for item in "${missing[@]}"; do
    printf '  - %s\n' "$item" >&2
  done
  exit 2
fi

admin_url="${live_url%/*}/postgres"
read_tables() { psql -X -A -t "$1" -c "SELECT count(*) FROM information_schema.tables WHERE table_schema='public'" 2>/dev/null; }

before_tables="$(read_tables "$live_url")" || refuse "the live database at DATABASE_URL cannot be read — the gate compares it before and after; make it reachable and give psql the same credential the deployment uses"
live_present="$(psql -X -A -t "$admin_url" -c "SELECT count(*) FROM pg_database WHERE datname='${live_db}'" 2>/dev/null)" || refuse "the live database's server at ${admin_url} cannot be read — the drill and the gate both read it"
[ "$live_present" = "1" ] || refuse "the live database ${live_db} does not exist at DATABASE_URL — check the connection string"

log_file="$(mktemp)"
trap 'rm -f "$log_file"' EXIT
DATABASE_URL="$live_url" AGE_KEY_FILE="$key" BACKUP_DIR="$backup_dir" SCRATCH_DB="$scratch" \
  SECRETS_DIR="$secrets" ROLES_SQL="$roles_sql" RESTORE_ASSERT_TABLES="${RESTORE_ASSERT_TABLES:-settings}" \
  bash "$repo/deploy/backup/restore-drill.sh" 2>&1 | tee "$log_file"
drill_status="${PIPESTATUS[0]}"
[ "$drill_status" -eq 0 ] || fail "the drill exited ${drill_status}: $(tail -n 3 "$log_file" | tr '\n' ' ')"

grep -q 'restore drill PASSED' "$log_file" || fail "the drill did not reach its PASSED line"
tables="$(sed -n 's/.*restored tables: \([0-9][0-9]*\)/\1/p' "$log_file" | tail -1)"
rows="$(sed -n 's/.*app role reads settings: \([0-9][0-9]*\) row(s)/\1/p' "$log_file" | tail -1)"
closed_email="$(sed -n 's/.*closed accounts with an email: \([0-9][0-9]*\)/\1/p' "$log_file" | tail -1)"
[ -n "$tables" ] && [ "$tables" -gt 0 ] || fail "the drill restored no table (restored tables: ${tables:-none})"
[ -n "$rows" ] && [ "$rows" -gt 0 ] || fail "the api role read no settings row after the restore (${rows:-none})"
[ -n "$closed_email" ] || fail "the drill logged no closed-account email count — the closed-account redaction assertion did not run"
[ "$closed_email" = "0" ] || fail "${closed_email} closed account(s) still hold an email in the restored archive"
closed_submissions="$(sed -n 's/.*submissions of closed accounts: \([0-9][0-9]*\)/\1/p' "$log_file" | tail -1)"
[ -n "$closed_submissions" ] || fail "the drill logged no closed-account submission count — the submission erasure assertion did not run"
[ "$closed_submissions" = "0" ] || fail "${closed_submissions} submission(s) of closed account(s) survive in the restored archive"

dropped="$(psql -X -A -t "$admin_url" -c "SELECT count(*) FROM pg_database WHERE datname='${scratch}'" 2>/dev/null)"
[ "$dropped" = "0" ] || fail "the scratch database ${scratch} still exists after the drill"
after_tables="$(read_tables "$live_url")" || fail "the live database could not be read after the drill"
[ "$after_tables" = "$before_tables" ] ||
  fail "the live database changed during the drill: ${before_tables} table(s) before, ${after_tables} after"

printf 'restore gate: OK — %s tables restored, %s settings row(s) read by the api role, %s dropped, live %s unchanged (%s tables)\n' \
  "$tables" "$rows" "$scratch" "$live_db" "$before_tables"
