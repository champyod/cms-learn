#!/usr/bin/env bash
# Imports the shipped bank into a scratch cluster and proves the import is idempotent.
#
# The plan's falsification is the third assertion onwards: a second seed of the same bank must write
# nothing, leave the row counts identical, and not move the content version. A seeder that rewrote every
# row on every start would still "work" — it would just make every restart a migration.
#
# Skips (exit 77) when the PostgreSQL server binaries are not installed, so a checkout without them
# reports a skip rather than a failure.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
seeder="${1:-$repo/build/safety/services/bank/cms_seed_content}"

# shellcheck source=tools/postgres-cluster.sh
. "$repo/tools/postgres-cluster.sh"

if [ ! -x "$seeder" ]; then
  echo "content gate FAILED: no seeder at $seeder; build it with: cmake --build --preset safety" >&2
  exit 1
fi

pg_cluster_binaries
for tool in initdb pg_ctl psql; do
  command -v "$tool" >/dev/null 2>&1 || { echo "  skipped: $tool is not installed"; exit 77; }
done

if [ ! -f "$repo/deploy/postgres/roles.sql" ] || [ ! -f "$repo/tools/apply-plan.sh" ]; then
  echo "  skipped: this tree has no deploy/ or tools/"
  exit 77
fi

work="$(mktemp -d)"
port=$((56000 + (RANDOM % 500)))
database=cmslearn_content_gate

cleanup() {
  pg_cluster_stop "$work" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

psql_db() { psql -X -h "$work" -p "$port" -U postgres -d "$database" -tAc "$1" 2>/dev/null; }

pg_cluster_prepare "$work" || { echo "  [!!] the cluster cannot be handed to the postgres user"; exit 1; }
pg_cluster_init "$work" >"$work/initdb.log" 2>&1 || { echo "  [!!] initdb failed"; exit 1; }
pg_cluster_start "$work" "$port" "$work/pg.log" >/dev/null 2>&1 || { echo "  [!!] pg_ctl failed"; exit 1; }
# The plan is rendered for the deployment owner, and pgschema refuses a plan whose role is absent - which is
# what this gate reported as "[!!] apply-plan failed" until the trace named it. check-db.sh creates the same
# role through the same helper; this gate was the one left out, because nothing compared the two.
pg_cluster_create_owner "$repo" "$work" "$port" \
  || { echo "  [!!] the deployment owner role the plan is rendered for cannot be created"; exit 1; }
roles_script="$work/roles-bootstrap.sql"
pg_cluster_roles_script "$repo/deploy/postgres/roles.sql" "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -v ON_ERROR_STOP=1 -f "$roles_script" >/dev/null 2>&1 \
  || { echo "  [!!] deploy/postgres/roles.sql failed"; exit 1; }
rm -f "$roles_script"
psql -X -h "$work" -p "$port" -U postgres -q -c "CREATE DATABASE $database" >/dev/null 2>&1
if ! PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
     bash "$repo/tools/apply-plan.sh" >"$work/apply.log" 2>&1; then
    echo "  [!!] apply-plan failed"
    tail -20 "$work/apply.log"
    # A refusal that prints nothing is what made this failure unreadable: apply-plan exits before it
    # explains itself, so the trace is replayed to name the command that refused.
    PGHOST="$work" PGPORT="$port" PGDATABASE="$database" PGUSER=postgres \
      bash -x "$repo/tools/apply-plan.sh" >"$work/apply-trace.log" 2>&1 || true
    echo "  the last commands apply-plan ran:"
    tail -15 "$work/apply-trace.log" | sed 's/^++* //'
    exit 1
  fi

export CMSLEARN_DATABASE_URL="host=$work port=$port dbname=$database user=postgres"

expected_tasks=$(find "$repo/content/tasks" -mindepth 2 -maxdepth 2 -name task.json | wc -l)
expected_topics=$(bun -e 'console.log(JSON.parse(await Bun.file(process.argv.at(-1)).text()).topics.length)' "$repo/content/topics.json" 2>/dev/null)
expected_examples=$(find "$repo/content/tasks" -name '*.in' | wc -l)

first="$(env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY "$seeder" --content "$repo/content" 2>&1)"
if [ $? -eq 0 ]; then ok "the first import succeeds"; else bad "the first import succeeds" "$first"; fi
if [[ "$first" == *"(changed)"* ]]; then ok "the first import reports a change"; else bad "the first import reports a change" "$first"; fi

version_after_first="$(psql_db 'SELECT version FROM content_seed')"
tasks="$(psql_db 'SELECT count(*) FROM tasks')"
topics="$(psql_db 'SELECT count(*) FROM topics')"
examples="$(psql_db 'SELECT count(*) FROM task_examples')"

[ "$tasks" = "$expected_tasks" ] && ok "every task directory became $tasks row(s)" \
  || bad "every task directory became a row" "expected $expected_tasks, found $tasks"
[ "$topics" = "$expected_topics" ] && ok "the whole vocabulary landed ($topics topic(s))" \
  || bad "the whole vocabulary landed" "expected $expected_topics, found $topics"
[ "$examples" = "$expected_examples" ] && ok "every example landed ($examples row(s))" \
  || bad "every example landed" "expected $expected_examples, found $examples"

duplicates="$(psql_db 'SELECT count(*) FROM (SELECT id, version FROM tasks GROUP BY id, version HAVING count(*) > 1) AS d')"
[ "$duplicates" = "0" ] && ok "no task was inserted twice" || bad "no task was inserted twice" "$duplicates duplicate key(s)"

hashes="$(psql_db "SELECT count(*) FROM tasks WHERE content_hash !~ '^[0-9a-f]{64}\$'")"
[ "$hashes" = "0" ] && ok "every task carries a sha-256 digest" || bad "every task carries a digest" "$hashes bad"

second="$(env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY "$seeder" --content "$repo/content" 2>&1)"
if [[ "$second" == *"(unchanged)"* ]]; then ok "the second import of the same bank changes nothing"; \
  else bad "the second import changes nothing" "$second"; fi

version_after_second="$(psql_db 'SELECT version FROM content_seed')"
[ "$version_after_first" = "$version_after_second" ] \
  && ok "the content version did not move ($version_after_first)" \
  || bad "the content version did not move" "$version_after_first -> $version_after_second"

[ "$(psql_db 'SELECT count(*) FROM tasks')" = "$tasks" ] \
  && ok "the second import left the task count alone" || bad "the second import left the task count alone" "it moved"

third="$(env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY "$seeder" --content "$repo/content" 2>&1)"
[ "$(psql_db 'SELECT version FROM content_seed')" = "$version_after_first" ] \
  && ok "a third import still reports version $version_after_first" || bad "a third import is still a no-op" "$third"

expected_tracks=$(bun -e 'console.log(JSON.parse(await Bun.file(process.argv.at(-1)).text()).tracks.length)' "$repo/content/tracks.json" 2>/dev/null)
expected_stages=$(bun -e 'console.log(JSON.parse(await Bun.file(process.argv.at(-1)).text()).tracks.reduce((sum, t) => sum + t.stages.length, 0))' "$repo/content/tracks.json" 2>/dev/null)

tracks="$(psql_db 'SELECT count(*) FROM tracks')"
stages="$(psql_db 'SELECT count(*) FROM track_stages')"
tags="$(psql_db 'SELECT count(*) FROM stage_tags')"

[ "$tracks" = "$expected_tracks" ] && ok "every route landed ($tracks track(s))" \
  || bad "every route landed" "expected $expected_tracks, found $tracks"
[ "$stages" = "$expected_stages" ] && ok "every stage landed ($stages stage(s))" \
  || bad "every stage landed" "expected $expected_stages, found $stages"
[ "$tags" -gt 0 ] && ok "stage tags resolve to the vocabulary ($tags row(s))" \
  || bad "stage tags resolve to the vocabulary" "none"

# The plan's E4.2 falsification, end to end: a third route is appended to a copy of the content tree and
# imported without touching a line of code. Re-importing the original must remove it again, because the
# seeder owns it.
cp -R "$repo/content" "$work/content"
bun run - "$work/content/tracks.json" <<'JS_ADD'
import { readFileSync, writeFileSync } from "node:fs";
const path = process.argv[2];
const data = JSON.parse(readFileSync(path, "utf8"));
data.tracks.push({
  id: "t-third",
  title: { en: "Third route", th: "เส้นทางที่สาม" },
  description: { en: "A route the gate added.", th: "เส้นทางที่เกตเพิ่มเข้ามา" },
  stages: [{
    id: "st-third-start",
    title: { en: "Start", th: "เริ่ม" },
    difficulty: { min: 800, max: 1200 },
    tags: ["io", "sorting"],
  }],
});
writeFileSync(path, JSON.stringify(data, null, 2));
JS_ADD

third_route="$(env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY "$seeder" --content "$work/content" 2>&1)"
if [ $? -eq 0 ]; then
  ok "a third route imports without a code change"
else
  bad "a third route imports without a code change" "$third_route"
fi
[ "$(psql_db 'SELECT count(*) FROM tracks')" = "$((expected_tracks + 1))" ] \
  && ok "the third route is in the database" \
  || bad "the third route is in the database" "$(psql_db 'SELECT count(*) FROM tracks') track(s)"

original_again="$(env -u CMSLEARN_S3_ENDPOINT -u CMSLEARN_S3_REGION -u CMSLEARN_S3_BUCKET -u CMSLEARN_S3_ACCESS_KEY_ID -u CMSLEARN_S3_SECRET_ACCESS_KEY "$seeder" --content "$repo/content" 2>&1)"
[ "$(psql_db 'SELECT count(*) FROM tracks')" = "$expected_tracks" ] \
  && ok "re-importing the original removes the route the data dropped" \
  || bad "re-importing the original removes the dropped route" \
        "$(psql_db 'SELECT count(*) FROM tracks') track(s) left; the seeder said: $original_again"

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
