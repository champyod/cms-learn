#!/usr/bin/env bash
# Drives the comparisons route through the real panel listener: no session answers 401, an administrator with
# no membership in the classroom answers 403, and the classroom's owner reads an empty list before anything
# is measured. Skips (exit 77) when the cluster tools or the schema inputs are absent.
set -uo pipefail

binary="${1:?usage: comparisons_route_e2e.sh <path to cms_api>}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"

# shellcheck source=../../../tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql curl; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done
if [ ! -f "$repo/deploy/postgres/roles.sql" ] || [ ! -f "$repo/tools/apply-plan.sh" ]; then
  echo "  skipped: this tree has no deploy/ or tools/ to apply a schema from"
  exit 77
fi

work="$(mktemp -d)"
port=$((58400 + (RANDOM % 300)))
listen_port=$((20600 + (RANDOM % 300)))
panel_port=$((20900 + (RANDOM % 300)))
database=cmslearn_comparisons_probe

owner="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee41"
owner_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee42"
owner_role="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee43"
stranger="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee44"
stranger_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee45"
classroom="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee46"

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() {
  printf '  [!!]   %s\n' "$1"
  [ -n "${2:-}" ] && printf '%s\n' "$2"
  fail=$((fail + 1))
}
cleanup() {
  [ -n "${api_pid:-}" ] && kill "$api_pid" 2>/dev/null
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pg_cluster_prepare "$work" || { echo "  [!!] the scratch cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { tail -3 "$work/initdb.log"; exit 1; }
pg_cluster_start "$work" "$port" "$work/server.log" >/dev/null 2>&1 || { tail -3 "$work/server.log"; exit 1; }

psql_db() { psql -X -h "$work" -p "$port" -U postgres -d "$database" -q -v ON_ERROR_STOP=1 "$@"; }
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$repo/deploy/postgres/roles.sql" >/dev/null 2>&1
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $database" >/dev/null 2>&1
PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || { echo "  [!!] apply-plan failed"; tail -5 "$work/apply.log"; exit 1; }

# One administrator that holds submission:read and owns the classroom, one that holds it and belongs nowhere.
psql_db <<SQL >/dev/null || { echo "  [!!] fixture insert failed"; exit 1; }
INSERT INTO admin_accounts (id, handle, status) VALUES ('$owner', 'compare-owner', 'active');
INSERT INTO admin_accounts (id, handle, status) VALUES ('$stranger', 'compare-stranger', 'active');
INSERT INTO roles (id, name) VALUES ('$owner_role', 'comparisons_owner');
INSERT INTO role_capabilities (role_id, capability) VALUES ('$owner_role', 'submission:read');
INSERT INTO admin_roles (admin_id, role_id) VALUES ('$owner', '$owner_role');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$owner_session', 'admin', '$owner', now() + interval '1 hour');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$stranger_session', 'admin', '$stranger', now() + interval '1 hour');
INSERT INTO classrooms (id, name, created_by) VALUES ('$classroom', 'compare-probe', '$owner');
INSERT INTO classroom_members (classroom_id, admin_id, role) VALUES ('$classroom', '$owner', 'owner');
SQL

cat >"$work/host.env" <<ENV
CMSLEARN_LISTEN_ADDRESS=127.0.0.1
CMSLEARN_LISTEN_PORT=$listen_port
CMSLEARN_PANEL_LISTEN_ADDRESS=127.0.0.1
CMSLEARN_PANEL_LISTEN_PORT=$panel_port
CMSLEARN_DATABASE_URL=host=$work port=$port dbname=$database user=postgres
CMSLEARN_SEAL_KEY=0123456789abcdef0123456789abcdef
CMSLEARN_BOOTSTRAP_ADMIN=operator@example.org
CMSLEARN_TLS_MODE=proxy
CMSLEARN_ADMIN_SOCKET=$work/admin.sock
CMSLEARN_ADMIN_UID=$(id -u)
CMSLEARN_TEMPLATE_ROOT=$repo/services/api/templates
CMSLEARN_STATIC_ROOT=$repo/web/public
ENV

CMSLEARN_HOST_FILE="$work/host.env" "$binary" >"$work/api.log" 2>&1 &
api_pid=$!
sleep 2
if ! kill -0 "$api_pid" 2>/dev/null; then
  bad "the api started" "$(tail -3 "$work/api.log")"
  printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
  exit 1
fi
ok "the api started"

url="http://127.0.0.1:$panel_port/admin/comparisons?classroom=$classroom&task=probe&version=1"
code="$(curl -s -o /dev/null -w '%{http_code}' "$url")"
[ "$code" = "401" ] && ok "a request with no session answers 401" || bad "a request with no session answers 401" "$code"

code="$(curl -s -o /dev/null -w '%{http_code}' -H "Cookie: cms_session=$stranger_session" "$url")"
[ "$code" = "403" ] && ok "an administrator with no membership answers 403" || bad "an administrator with no membership answers 403" "$code"

body="$(curl -s -H "Cookie: cms_session=$owner_session" "$url")"
[ "$body" = "[]" ] && ok "the classroom's owner reads an empty list" || bad "the classroom's owner reads an empty list" "$body"

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
