#!/usr/bin/env bash
# Drives the generation stream through the real panel listener: an administrator holding generation:write
# reads one state event for a job, the response is text/event-stream, its single event names the step count
# and the step line, and the connection closes. A caller without the capability is refused by name, and a
# job id that does not exist answers 404 rather than an empty stream.
#
# It skips (exit 77) when the PostgreSQL server binaries, curl or the schema inputs are not present.
set -uo pipefail

binary="${1:?usage: generation_stream_e2e.sh <path to cms_api>}"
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
port=$((58500 + (RANDOM % 300)))
listen_port=$((20800 + (RANDOM % 300)))
panel_port=$((21200 + (RANDOM % 300)))
database=cmslearn_generation_stream_probe

engineer="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee51"
engineer_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee52"
engineer_role="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee53"
reader="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee54"
reader_session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee55"
reader_role="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee56"
job_id=""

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

# One administrator holding generation:write, one holding content:read only, and one queued job of a task
# version the foreign key can check.
psql_db <<SQL >/dev/null || { echo "  [!!] fixture insert failed"; exit 1; }
INSERT INTO admin_accounts (id, handle, status) VALUES ('$engineer', 'stream-engineer', 'active');
INSERT INTO admin_accounts (id, handle, status) VALUES ('$reader', 'stream-reader', 'active');
INSERT INTO roles (id, name) VALUES ('$engineer_role', 'generation_stream_engineer');
INSERT INTO roles (id, name) VALUES ('$reader_role', 'generation_stream_reader');
INSERT INTO role_capabilities (role_id, capability) VALUES ('$engineer_role', 'generation:write');
INSERT INTO role_capabilities (role_id, capability) VALUES ('$reader_role', 'content:read');
INSERT INTO admin_roles (admin_id, role_id) VALUES ('$engineer', '$engineer_role');
INSERT INTO admin_roles (admin_id, role_id) VALUES ('$reader', '$reader_role');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$engineer_session', 'admin', '$engineer', now() + interval '1 hour');
INSERT INTO sessions (id, account_kind, admin_id, expires_at)
  VALUES ('$reader_session', 'admin', '$reader', now() + interval '1 hour');
INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms,
                   memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash)
  VALUES ('stream-probe', 1, 'draft', 'Probe', 'โพรบ', 900, 1000, 256, 512, 'token', 'original', 'pending', '', '');
INSERT INTO generation_jobs (task_id, task_version, brief)
  VALUES ('stream-probe', 1, 'a task about adding n values, easy');
SQL

# The job's id is the identity column's, read back rather than assumed.
job_id="$(psql -X -h "$work" -p "$port" -U postgres -d "$database" -q -A -t \
  -c "SELECT id FROM generation_jobs WHERE task_id = 'stream-probe' ORDER BY id DESC LIMIT 1;" 2>/dev/null)"
[ -n "$job_id" ] || { echo "  [!!] the queued job's id could not be read back"; exit 1; }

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

url="http://127.0.0.1:$panel_port/admin/generate/$job_id/stream"

code="$(curl -s -o /dev/null -w '%{http_code}' "$url")"
[ "$code" = "403" ] && ok "a request with no session answers 403" || bad "a request with no session answers 403" "$code"

code="$(curl -s -o "$work/reader.body" -w '%{http_code}' -H "Cookie: cms_session=$reader_session" "$url")"
if [ "$code" = "403" ] && ! grep -q 'event:' "$work/reader.body"; then
  ok "an administrator without generation:write is refused 403 and reads no event"
else
  bad "an administrator without generation:write is refused 403 and reads no event" "$code $(head -c 120 "$work/reader.body")"
fi

status="$(curl -s -o /dev/null -w '%{http_code}' -H "Cookie: cms_session=$engineer_session" "$url")"
[ "$status" = "200" ] && ok "the administrator holding generation:write is answered 200" || bad "the administrator holding generation:write is answered 200" "$status"

# The route closes after one event; a stream that stayed open would end this read at --max-time with a
# non-zero curl status, which is the failure the next assertion reports.
read_out="$(curl -s --max-time 10 --no-buffer -D "$work/stream.headers" -o "$work/stream.body" -w '%{http_code}' \
  -H "Cookie: cms_session=$engineer_session" "$url")"
[ "$read_out" = "200" ] && ok "the stream answers 200" || bad "the stream answers 200" "$read_out"

grep -qi '^content-type:.*text/event-stream' "$work/stream.headers" \
  && ok "the stream is served as text/event-stream" \
  || bad "the stream is served as text/event-stream" "$(grep -i '^content-type:' "$work/stream.headers")"

events="$(grep -c '^event:' "$work/stream.body")"
[ "$events" = "1" ] && ok "the stream carries one event" || bad "the stream carries one event" "$events"

grep -q '^event: state$' "$work/stream.body" \
  && ok "the event is state" \
  || bad "the event is state" "$(cat "$work/stream.body")"

data="$(grep '^data: ' "$work/stream.body" | head -1 | sed 's/^data: //')"
[ -n "$data" ] || bad "the event carries one data line" "$(cat "$work/stream.body")"
[ -n "$data" ] && ok "the event carries one data line"

for field in steps_done steps_line; do
  printf '%s' "$data" | grep -q "\"$field\":" \
    && ok "the event data names $field" \
    || bad "the event data names $field" "$data"
done

[ "$(tail -c 2 "$work/stream.body" | od -An -tx1 | tr -d ' \n')" = "0a0a" ] \
  && ok "the body ends with the event terminator" \
  || bad "the body ends with the event terminator" "$(tail -c 4 "$work/stream.body" | od -An -c)"

curl -s --max-time 10 -o /dev/null --no-buffer -H "Cookie: cms_session=$engineer_session" "$url" \
  && ok "the connection closes after the event" \
  || bad "the connection closes after the event" "curl did not see the stream close"

code="$(curl -s -o /dev/null -w '%{http_code}' -H "Cookie: cms_session=$engineer_session" \
  "http://127.0.0.1:$panel_port/admin/generate/999999/stream")"
[ "$code" = "404" ] && ok "a job id that does not exist answers 404" || bad "a job id that does not exist answers 404" "$code"

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
