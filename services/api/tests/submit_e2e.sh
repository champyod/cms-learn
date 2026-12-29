#!/usr/bin/env bash
# Posts a submission through the real route and checks the row it left.
#
# It skips (exit 77) when the PostgreSQL server binaries are not installed.
set -uo pipefail

binary="${1:?usage: submit_e2e.sh <path to cms_api>}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
principal_value="${2:-$(cd "$(dirname "$binary")/.." && pwd)/bank/cms_principal_value}"

# shellcheck source=../../../tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql curl; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done
if [ ! -x "$principal_value" ]; then
  echo "  skipped: this tree has no cms_principal_value at $principal_value"
  exit 77
fi

work="$(mktemp -d)"
port=$((57000 + (RANDOM % 400)))
listen_port=$((19000 + (RANDOM % 400)))
database=cmslearn_submit_probe
account="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee01"
session="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeee02"

cleanup() {
  [ -n "${api_pid:-}" ] && kill "$api_pid" 2>/dev/null
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

psql_db() { psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq "$@"; }

pg_cluster_prepare "$work" || { echo "  [!!] the cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "  [!!] initdb failed"; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "  [!!] pg_ctl failed"; exit 1; }

# The scratch cluster is built the way the deployment builds one: the plan's owner role exists before
# apply-plan runs, so a role the schema references is never missing.
pg_cluster_create_owner "$repo" "$work" "$port" \
  || { echo "  [!!] the deployment owner role cannot be created"; exit 1; }
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$repo/deploy/postgres/roles.sql" >/dev/null 2>&1
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $database" >/dev/null 2>&1
PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || { echo "  [!!] apply-plan failed"; tail -5 "$work/apply.log"; exit 1; }

# A learner, a live session and a published task the learner may see: the facts the route needs. The second
# task is published but has no visibility row, so it must be unreachable for submission.
everyone="$("$principal_value" everyone)"
psql_db <<SQL >/dev/null || { echo "  [!!] fixture insert failed"; exit 1; }
INSERT INTO learner_accounts (id, handle, status) VALUES ('$account', 'submitter', 'active');
INSERT INTO sessions (id, account_kind, learner_id, expires_at)
VALUES ('$session', 'learner', '$account', now() + interval '1 hour');
INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms,
                   memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash)
VALUES ('probe-task', 1, 'draft', 'Probe', 'ทดสอบ', 900, 1000, 256, 512, 'token', 'original',
        'pending', 'int main() {}', repeat('a', 64)),
       ('hidden-task', 1, 'draft', 'Hidden', 'ซ่อน', 900, 1000, 256, 512, 'token', 'original',
        'pending', 'int main() {}', repeat('b', 64));
-- ADR 0046 §2: a task row cannot be created verified, so the fixture builds the certificate it needs and moves the
-- verification with the guarded UPDATE the trigger allows.
INSERT INTO generation_jobs (task_id, task_version)
SELECT id, version FROM tasks WHERE id IN ('probe-task', 'hidden-task')
ON CONFLICT (task_id, task_version) DO NOTHING;
INSERT INTO generation_certificates (job_id, task_id, task_version, outcome, checks, commit_id, evidence)
SELECT j.id, t.id, t.version, 'verified', '["the submit route fixture certified this task"]'::jsonb, repeat('c', 40), '{}'::jsonb
  FROM tasks t JOIN generation_jobs j ON j.task_id = t.id AND j.task_version = t.version
 WHERE t.id IN ('probe-task', 'hidden-task');
UPDATE tasks SET verification = 'verified' WHERE id IN ('probe-task', 'hidden-task') AND version = 1;
-- Publishing needs the certificate that came before it (ADR 0057): the row is created draft, certified, then published.
UPDATE tasks SET status = 'published' WHERE verification = 'verified';
INSERT INTO task_visibility (task_id, principal_id) VALUES ('probe-task', $everyone);
SQL

cat >"$work/host.env" <<ENV
CMSLEARN_LISTEN_ADDRESS=127.0.0.1
CMSLEARN_LISTEN_PORT=$listen_port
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

reply="$(curl -s --max-time 20 -w '\n%{http_code}' \
  -X POST "http://127.0.0.1:$listen_port/tasks/probe-task/submit" \
  --data-urlencode "source=int main() { return 0; }" \
  -H "Cookie: cms_session=$session")"
status="$(printf '%s' "$reply" | tail -1)"
[ "$status" = "303" ] && ok "the submission is accepted and redirected" \
  || bad "the submission is accepted and redirected" "HTTP $status: $(printf '%s' "$reply" | head -1)"

stored="$(psql_db -c "SELECT count(*) FROM submissions WHERE account_id = '$account' AND task_id = 'probe-task'")"
[ "$stored" = "1" ] && ok "the submission row exists and names the account from the session" \
  || bad "the submission row exists" "found $stored row(s)"

body="$(psql_db -c "SELECT source FROM submissions WHERE account_id = '$account'")"
[ "$body" = "int main() { return 0; }" ] && ok "the program survived the form encoding" \
  || bad "the program survived the form encoding" "stored: $body"

# The submission also records the learner's first touch of the task, which is what makes "unseen" mean
# anything (ADR 0022): one row, attempted, with the attempt time written once.
recorded="$(psql_db -c "SELECT count(*) FROM progress WHERE account_id = '$account' AND task_id = 'probe-task'")"
[ "$recorded" = "1" ] && ok "the submission recorded the learner's first attempt" \
  || bad "the submission recorded the learner's first attempt" "found $recorded row(s)"
first_attempt="$(psql_db -c "SELECT attempted_at FROM progress WHERE account_id = '$account'")"

# Without the cookie the route must refuse rather than write a row for nobody.
status="$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 \
  -X POST "http://127.0.0.1:$listen_port/tasks/probe-task/submit" --data "source=x")"
[ "$status" = "400" ] && ok "a submission with no session is refused" \
  || bad "a submission with no session is refused" "HTTP $status"
count="$(psql_db -c "SELECT count(*) FROM submissions")"
[ "$count" = "1" ] && ok "the refused submission wrote no row" \
  || bad "the refused submission wrote no row" "$count row(s)"
progress_rows="$(psql_db -c "SELECT count(*) FROM progress")"
[ "$progress_rows" = "1" ] && ok "the refused submission wrote no attempt row" \
  || bad "the refused submission wrote no attempt row" "$progress_rows row(s)"

# A published task with no visibility row is not servable, so it is not writable either.
status="$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 \
  -X POST "http://127.0.0.1:$listen_port/tasks/hidden-task/submit" \
  --data "source=int main() { return 0; }" -H "Cookie: cms_session=$session")"
[ "$status" = "400" ] && ok "a submission to a task with no visibility row is refused" \
  || bad "a submission to a task with no visibility row is refused" "HTTP $status"
count="$(psql_db -c "SELECT count(*) FROM submissions")"
[ "$count" = "1" ] && ok "the hidden task's refused submission wrote no row" \
  || bad "the hidden task's refused submission wrote no row" "$count row(s)"

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
