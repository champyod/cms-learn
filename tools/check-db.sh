#!/usr/bin/env bash
# Database layer gate.
#
# db/include/cms/db/tables.hpp is generated, and every C++ query in the database layer depends on it
# naming every column the plan creates. This gate starts the same scratch cluster tools/check-schema.sh
# starts, applies deploy/plan through the production wrapper, renders the header with
# tools/render-tables.sh and compares the two byte for byte. A hand edit, a column the schema gained,
# and a table the schema lost all fail here, and the failure names the table and column that differ.
#
# Needs PostgreSQL server binaries (initdb, pg_ctl) matching the version in release.toml.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
committed="$repo/db/include/cms/db/tables.hpp"
# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"
work="$(mktemp -d)"
port=55433
database=cmslearn_gate

die() { printf 'db gate FAILED: %s\n' "$*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pg_cluster_binaries
for tool in initdb pg_ctl createdb psql; do
  command -v "$tool" >/dev/null 2>&1 || die "$tool is not installed"
done

[ -f "$committed" ] || die "db/include/cms/db/tables.hpp is missing; render it from the plan"

pg_cluster_prepare "$work" || die "the scratch cluster cannot be handed to the postgres user"
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 \
  || die "initdb failed; see $work/initdb.log"
pg_cluster_start "$work" "$port" "$work/server.log" >/dev/null 2>&1 \
  || die "the scratch cluster did not start; see $work/server.log"

# The deployment owns its database as POSTGRES_USER, which is the role deploy/plan is rendered for; without
# it pgschema refuses the plan before the header is compared, and this gate reports an owner it never
# created as drift. check-live builds the same role through this helper; check-schema creates it inline.
pg_cluster_create_owner "$repo" "$work" "$port" \
  || die "the deployment owner role the plan is rendered for cannot be created"

roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null \
  || die "deploy/postgres/roles.sql failed"
rm -f "$roles_script"
createdb -h "$work" -p "$port" -U postgres "$database" || die "could not create $database"

PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || die "tools/apply-plan.sh failed; see $work/apply.log"

PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/render-tables.sh" "$work/tables.hpp" \
  || die "tools/render-tables.sh could not describe the schema"

# The header must describe exactly the tables that exist before any byte is compared, so a missing or
# invented table is reported as such rather than as a diff of unrelated lines.
psql -X -h "$work" -p "$port" -U postgres -d "$database" -q -t -A -v ON_ERROR_STOP=1 -c \
  "select table_name from information_schema.tables
   where table_schema = 'public' and table_type = 'BASE TABLE'" \
  | LC_ALL=C sort > "$work/db-tables.txt"

grep -o '^  SQLPP_CREATE_NAME_TAG_FOR_SQL_AND_CPP([a-z0-9_]*,' "$committed" \
  | sed 's/.*(\([a-z0-9_]*\),/\1/' | LC_ALL=C sort > "$work/header-tables.txt" \
  || die "the committed header declares no tables"

# Both lists are C-sorted, so comm must be too: another collation makes it exit 1 and set -e abort first.
missing_in_header="$(LC_ALL=C comm -23 "$work/db-tables.txt" "$work/header-tables.txt")"
invented_in_header="$(LC_ALL=C comm -13 "$work/db-tables.txt" "$work/header-tables.txt")"
if [ -n "$missing_in_header" ] || [ -n "$invented_in_header" ]; then
  printf 'db gate FAILED: the header and the schema disagree about which tables exist\n' >&2
  if [ -n "$missing_in_header" ]; then
    printf '%s\n' "$missing_in_header" | sed 's/^/  in the schema, no struct in the header: /' >&2
  fi
  if [ -n "$invented_in_header" ]; then
    printf '%s\n' "$invented_in_header" | sed 's/^/  in the header, no table in the schema: /' >&2
  fi
  exit 1
fi

first_differing_line() {
  awk 'NR == FNR { generated[FNR] = $0; next }
       $0 != generated[FNR] { print FNR; exit }' "$1" "$2"
}

nearest_table() {
  head -n "$2" "$1" \
    | awk '/^struct [A-Za-z0-9_]+_ \{$/ { name = $2; sub(/_$/, "", name) } END { print name }'
}

nearest_column() {
  head -n "$2" "$1" | awk '/^  struct [A-Za-z0-9]+ \{$/ { name = $2 } END { print name }'
}

report_drift() {
  local generated="$1" committed_file="$2" line from to
  line="$(first_differing_line "$generated" "$committed_file")"
  [ -n "$line" ] || line="$(( $(wc -l < "$committed_file") + 1 ))"
  from=$(( line > 3 ? line - 3 : 1 ))
  to=$(( line + 3 ))
  printf 'db gate FAILED: the committed header first differs at line %s\n' "$line" >&2
  printf '  committed header: %s.%s\n' \
    "$(nearest_table "$committed_file" "$line")" "$(nearest_column "$committed_file" "$line")" >&2
  printf '  the schema:       %s.%s\n' \
    "$(nearest_table "$generated" "$line")" "$(nearest_column "$generated" "$line")" >&2
  printf '  --- committed\n' >&2
  sed -n "${from},${to}p" "$committed_file" | sed 's/^/  /' >&2
  printf '  --- generated from the schema\n' >&2
  sed -n "${from},${to}p" "$generated" | sed 's/^/  /' >&2
  exit 1
}

cmp -s "$work/tables.hpp" "$committed" \
  || report_drift "$work/tables.hpp" "$committed"

note "$(wc -l < "$work/db-tables.txt") table(s) in public"
note "$(grep -c '^  struct ' "$committed") column(s) described"
note "db/include/cms/db/tables.hpp is what the plan renders"
