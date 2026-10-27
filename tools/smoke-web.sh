#!/usr/bin/env bash
# Served-page smoke: `next build` proves the app compiles, this proves it serves the right words.
#
# The two failure shapes a build cannot see are a page that renders the wrong locale's copy and a
# token layer that never reached the document (the CSS builds, the page loads, and everything is
# unstyled). Both are asserted here against a real server, plus the two 404s that prove a missing task
# or locale does not quietly render an empty page.
#
# Usage: bash tools/smoke-web.sh          (needs `web/.next/BUILD_ID`, i.e. a build)
set -uo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${WEB_SMOKE_PORT:-3111}"

if [ ! -f "$repo/web/.next/BUILD_ID" ]; then
  echo "web smoke — no build in web/.next; run 'bun run web:build' first" >&2
  exit 1
fi

task="$(ls "$repo/content/tasks" | head -1)"
if [ -z "$task" ]; then
  echo "web smoke — the bank has no task to smoke" >&2
  exit 1
fi

field() { python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["title"][sys.argv[2]])' "$1" "$2"; }
th_title="$(field "$repo/content/tasks/$task/task.json" th)"
en_title="$(field "$repo/content/tasks/$task/task.json" en)"

( cd "$repo/web" && exec bunx next start --port "$port" >/tmp/web-smoke-server.log 2>&1 ) &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT

ready=""
for _ in $(seq 1 60); do
  if [ "$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$port/th" 2>/dev/null)" = "200" ]; then
    ready="yes"
    break
  fi
  sleep 0.5
done
if [ -z "$ready" ]; then
  echo "web smoke — server never answered on 127.0.0.1:$port" >&2
  sed -n '1,20p' /tmp/web-smoke-server.log >&2
  exit 1
fi

pass=0
fail=0

ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
no() { printf '  [FAIL] %s\n' "$1"; fail=$((fail + 1)); }

expect_body() { # <name> <path> <needle>
  local name="$1" path="$2" needle="$3"
  if curl -s "http://127.0.0.1:$port$path" | grep -qF -- "$needle"; then ok "$name"; else no "$name"; fi
}

expect_status() { # <name> <path> <expected>
  local name="$1" path="$2" expected="$3" got
  got="$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$port$path")"
  if [ "$got" = "$expected" ]; then ok "$name ($got)"; else no "$name — got $got, expected $expected"; fi
}

echo "web smoke — task '$task' × TH/EN on port $port"

# Each locale renders its own copy: a TH page carrying the EN title is the bug this catches.
expect_body "th task title" "/th/tasks/$task" "$th_title"
expect_body "en task title" "/en/tasks/$task" "$en_title"
expect_body "th statement heading" "/th/tasks/$task" "<h2>"
expect_body "draft task is labelled unverified" "/th/tasks/$task" "ยังไม่ผ่านการตรวจสอบ"

# The entry screen exists, refuses honestly, and carries a real editor and a real upload control.
expect_body "submit screen refuses with the judge reason" "/th/tasks/$task/submit" "ยังส่งไม่ได้"
expect_body "submit screen has an editor" "/th/tasks/$task/submit" "<textarea"
expect_body "submit screen has a file input" "/th/tasks/$task/submit" 'type="file"'

# A missing task and a missing locale must 404, not render an empty page.
expect_status "unknown task" "/th/tasks/not-a-task" 404
expect_status "unknown locale" "/xx/tasks/$task" 404

# The design token layer reached the document, and the Thai-coverage font is served from the app.
expect_status "token stylesheet" "$(curl -s "http://127.0.0.1:$port/th" | grep -o '/_next/static/[^"]*\.css' | head -1)" 200
expect_body "token variables in the served css" "$(curl -s "http://127.0.0.1:$port/th" | grep -o '/_next/static/[^"]*\.css' | head -1)" "--accent:"
expect_status "thai mono font" "/fonts/ArundinaSansMono.ttf" 200

printf '\n%s check(s) passed, %s failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
