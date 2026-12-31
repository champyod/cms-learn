#!/usr/bin/env bash
# First-run bootstrap for PostgreSQL 18: apply deploy/postgres/roles.sql (6 logical databases,
# migrator/app roles, audit writer, least-privilege grants) and apply only the migrate:up section of
# each service's forward migrations, recording them in a schema_migrations ledger.
#
# Run once on a fresh cluster through the db-bootstrap compose service:
#   docker compose --profile bootstrap run --rm db-bootstrap
set -euo pipefail

: "${PGHOST:?PGHOST is required}"
: "${PGPORT:=5432}"
: "${PGUSER:?PGUSER is required}"
: "${PGPASSFILE:=/run/cmslearn/db.pgpass}"
export PGHOST PGPORT PGUSER PGPASSFILE

ROLES_SQL="${ROLES_SQL:-/bootstrap/roles.sql}"
MIGRATIONS_ROOT="${MIGRATIONS_ROOT:-/migrations}"
ROLE_PASSWORD_DIR="${ROLE_PASSWORD_DIR:-/run/secrets/roles}"

log() { printf '%s bootstrap: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"; }
fail() { printf 'bootstrap FAILED: %s\n' "$*" >&2; exit 1; }

[ -r "$ROLES_SQL" ] || fail "roles.sql not found at ${ROLES_SQL}"

ROLE_NAMES=(
  auth_migrator auth_app
  control_migrator control_app control_audit_writer
  bank_migrator bank_app
  classroom_migrator classroom_app
  submission_migrator submission_app
  generator_migrator generator_app
)

sql_escape() { printf '%s' "$1" | sed "s/'/''/g"; }

# Pass role passwords through stdin \set statements (never psql -v argv), then \i roles.sql.
roles_stdin="$(mktemp)"
trap 'rm -f "$roles_stdin"' EXIT
: > "$roles_stdin"
for role in "${ROLE_NAMES[@]}"; do
  file="${ROLE_PASSWORD_DIR}/${role}.password"
  [ -r "$file" ] || fail "missing role password file ${file}"
  password="$(cat "$file")"
  [ -n "$password" ] || fail "empty role password file ${file}"
  printf "\\set %s_password '%s'\n" "$role" "$(sql_escape "$password")" >> "$roles_stdin"
done
printf "\\i %s\n" "$ROLES_SQL" >> "$roles_stdin"

present=0
missing_roles=()
for role in "${ROLE_NAMES[@]}"; do
  exists="$(psql -X -A -t -d postgres -c "SELECT to_regrole('cms_${role}') IS NOT NULL;")"
  if [ "$exists" = "t" ]; then
    present=$((present + 1))
  else
    missing_roles+=("$role")
  fi
done
if [ "$present" -eq 0 ]; then
  log "applying ${ROLES_SQL} (6 logical databases, least-privilege roles)"
  psql -X -v ON_ERROR_STOP=1 -d postgres -f - < "$roles_stdin"
elif [ "${#missing_roles[@]}" -eq 0 ]; then
  log "all ${#ROLE_NAMES[@]} roles already exist; skipping roles.sql"
else
  fail "partial role set: ${present}/${#ROLE_NAMES[@]} roles exist, missing: ${missing_roles[*]}"
fi

up_section() {  # file: print only the migrate:up section, never migrate:down
  awk '
    /^-- migrate:up/ { in_up = 1; next }
    /^-- migrate:down/ { in_up = 0; exit }
    in_up { print }
  ' "$1"
}

apply_migrations() {
  local service="$1" db="$2" role="$3" dir file version body applied
  local password_file="${ROLE_PASSWORD_DIR}/${role#cms_}.password"
  dir="${MIGRATIONS_ROOT}/${service}/migrations"
  [ -d "$dir" ] || fail "missing migrations directory ${dir}"
  [ -r "$password_file" ] || fail "missing role password file ${password_file}"
  log "applying ${service} migrations to ${db} as ${role}"
  PGPASSWORD="$(cat "${password_file}")" psql -X -v ON_ERROR_STOP=1 -d "$db" -U "$role" -c \
      "CREATE TABLE IF NOT EXISTS public.schema_migrations (version text PRIMARY KEY, applied_at timestamptz NOT NULL DEFAULT now());" \
      >/dev/null
  while IFS= read -r file; do
    version="$(basename "$file" .sql)"
    applied="$(PGPASSWORD="$(cat "${password_file}")" \
      psql -X -A -t -v ON_ERROR_STOP=1 -d "$db" -U "$role" \
      -c "SELECT 1 FROM public.schema_migrations WHERE version = '${version}';")"
    if [ "$applied" = "1" ]; then
      log "  ${service}/${version}: already applied"
      continue
    fi
    body="$(up_section "$file")"
    if [ -z "$body" ]; then
      fail "migration ${file} has no -- migrate:up section"
    fi
    {
      printf "BEGIN;\n%s\n" "$body"
      printf "INSERT INTO public.schema_migrations (version) VALUES ('%s');\n" "$version"
      printf "COMMIT;\n"
    } | PGPASSWORD="$(cat "${password_file}")" \
      psql -X -v ON_ERROR_STOP=1 -d "$db" -U "$role" -f - >/dev/null
    log "  ${service}/${version}: applied (migrate:up only)"
  done < <(find "$dir" -maxdepth 1 -name '*.sql' -type f | sort)
}

apply_migrations auth cms_auth cms_auth_migrator
apply_migrations control cms_control cms_control_migrator
apply_migrations bank cms_bank cms_bank_migrator
apply_migrations classroom cms_classroom cms_classroom_migrator
apply_migrations submission cms_submission cms_submission_migrator
apply_migrations generator cms_generator cms_generator_migrator

log "bootstrap complete: roles.sql + 6 service migrate:up sets applied"
