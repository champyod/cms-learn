#!/usr/bin/env bash
# The unseen-task query must be served by progress's index, and the gate must be able to prove the
# index is what does it.
#
# The falsification is the second half: drop `progress_account_task_idx` and the same query must fall
# back to a sequential scan. That only means something if the tables are large enough for the planner to
# have a choice, so this inserts twenty thousand tasks and twenty thousand attempts before explaining.
#
# Skips (exit 77) when the PostgreSQL server binaries are not installed.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
seeder="${1:-$repo/build/safety/services/bank/cms_seed_content}"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

pg_cluster_binaries
for tool in initdb pg_ctl psql; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done
if [ ! -x "$seeder" ]; then
  echo "query-plan gate FAILED: no seeder at $seeder; build it with: cmake --build --preset safety" >&2
  exit 1
fi

work="$(mktemp -d)"
port=$((56500 + (RANDOM % 400)))
database=cmslearn_plan_gate
account="11111111-2222-4333-8444-555555555555"

cleanup() {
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
roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null 2>&1 \
  || { echo "  [!!] deploy/postgres/roles.sql failed"; exit 1; }
rm -f "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $database" >/dev/null 2>&1
PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
  bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1 \
  || { echo "  [!!] apply-plan failed"; tail -5 "$work/apply.log"; exit 1; }

  seed_out="$(CMSLEARN_DATABASE_URL="host=$work port=$port dbname=$database user=postgres" \
    env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY \
    "$seeder" --content "$repo/content" 2>&1)" \
  || { echo "  [!!] the seeder failed: ${seed_out}"; exit 1; }

# A learner and enough volume that the planner has a real choice.
psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq -v ON_ERROR_STOP=1 <<SQL >"$work/fixture.log" 2>&1
INSERT INTO learner_accounts (id, handle, email, status)
VALUES ('$account', 'plan_probe', 'plan_probe@example.org', 'active');

INSERT INTO topics (id, label_en, label_th) VALUES
  ('io', 'input/output', 'อินพุต/เอาต์พุต'),
  ('complexity', 'complexity', 'ความซับซ้อน')
ON CONFLICT (id) DO NOTHING;

INSERT INTO tasks (id, version, status, title_en, title_th, difficulty, time_limit_ms,
                   memory_used_limit_mb, memory_reserved_limit_mb, checker, origin, verification, solution, content_hash)
SELECT 'synthetic-' || value, 1, 'draft', 'Synthetic ' || value, 'สังเคราะห์ ' || value,
       800 + (value % 19) * 100, 1000, 256, 512, 'token', 'original', 'pending', 'int main() {}',
       repeat('a', 64)
FROM generate_series(1, 20000) AS value;

-- A row cannot be created verified (ADR 0046 §2), so the fixture builds one job and one certificate per task and
-- moves the verification with the guarded UPDATE, set-wise.
INSERT INTO generation_jobs (task_id, task_version)
SELECT id, version FROM tasks WHERE id LIKE 'synthetic-%'
ON CONFLICT (task_id, task_version) DO NOTHING;

INSERT INTO generation_certificates (job_id, task_id, task_version, outcome, checks, commit_id, evidence)
SELECT j.id, t.id, t.version, 'verified', '["the unseen-task fixture"]'::jsonb, repeat('c', 40), '{}'::jsonb
  FROM tasks t JOIN generation_jobs j ON j.task_id = t.id AND j.task_version = t.version
 WHERE t.id LIKE 'synthetic-%';

UPDATE tasks SET verification = 'verified', status = 'published' WHERE id LIKE 'synthetic-%' AND version = 1;

INSERT INTO task_topics (task_id, task_version, topic)
SELECT 'synthetic-' || value, 1, 'io' FROM generate_series(1, 20000) AS value;

-- Attempts are spread over five hundred learners so one account holds a small slice. A single account
-- with twenty thousand rows would make a hash anti-join the better plan and the index irrelevant, which
-- would prove the opposite of what this gate is for.
INSERT INTO learner_accounts (handle, email, status)
SELECT 'probe_' || value, 'probe_' || value || '@example.org', 'active'
FROM generate_series(0, 499) AS value;

INSERT INTO progress (account_id, task_id, task_version, status)
SELECT p.id, 'synthetic-' || series.value, 1, 'attempted'
FROM generate_series(1, 20000) AS series(value)
JOIN learner_accounts AS p ON p.handle = 'probe_' || (series.value % 500);

INSERT INTO progress (account_id, task_id, task_version, status)
SELECT '$account', 'synthetic-' || series.value, 1, 'attempted'
FROM generate_series(1, 40) AS series(value);

ANALYZE tasks;
ANALYZE task_topics;
ANALYZE progress;
SQL
if [ $? -ne 0 ]; then
  echo "  [!!] the fixture failed to load: $(tail -2 "$work/fixture.log" | tr '\n' ' ')" >&2
  exit 1
fi

seeded_tasks="$(psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq -c "SELECT count(*) FROM tasks WHERE id LIKE 'synthetic-%'")"
seeded_progress="$(psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAq -c "SELECT count(*) FROM progress")"
if [ "$seeded_tasks" -ne 20000 ] || [ "$seeded_progress" -ne 20040 ]; then
  echo "  [!!] the fixture did not load (tasks=$seeded_tasks progress=$seeded_progress); the plan below would say nothing" >&2
  fail=$((fail + 1))
fi

# The shape bank::next_unseen_task issues: published, carries a stage topic, inside the band, unattempted.
read -r -d '' query <<'SQL'
SELECT t.id, t.version
FROM tasks AS t
WHERE t.status = 'published'
  AND t.difficulty >= 800 AND t.difficulty <= 1200
  AND EXISTS (SELECT 1 FROM task_topics AS tt
              WHERE tt.task_id = t.id AND tt.task_version = t.version
                AND tt.topic IN ('io', 'complexity'))
  AND NOT EXISTS (SELECT 1 FROM progress AS p
                  WHERE p.account_id = '11111111-2222-4333-8444-555555555555'
                    AND p.task_id = t.id AND p.task_version = t.version)
ORDER BY t.difficulty, t.id
LIMIT 1
SQL

with_index="$(psql_db -c "EXPLAIN $query")"
if grep -q "progress_account_task_idx" <<<"$with_index"; then
  ok "the unattempted filter is served by progress_account_task_idx"
else
  bad "the unattempted filter is served by progress_account_task_idx" "$(head -3 <<<"$with_index")"
fi

psql_db -c "DROP INDEX progress_account_task_idx" >/dev/null 2>&1
without_index="$(psql_db -c "EXPLAIN $query")"
if grep -q "Seq Scan on progress" <<<"$without_index"; then
  ok "dropping the index falls back to a sequential scan"
else
  bad "dropping the index falls back to a sequential scan" "$(head -3 <<<"$without_index")"
fi

# The widened form must not be a different plan, or the falsification would only cover half the query.
widened="${query/800/600}"
widened="${widened/1200/1400}"
psql_db -c "CREATE UNIQUE INDEX progress_account_task_idx ON progress (account_id, task_id, task_version)" >/dev/null 2>&1
widened_plan="$(psql_db -c "EXPLAIN $widened")"
if grep -q "progress_account_task_idx" <<<"$widened_plan"; then
  ok "the widened band uses the same index"
else
  bad "the widened band uses the same index" "$(head -3 <<<"$widened_plan")"
fi

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
