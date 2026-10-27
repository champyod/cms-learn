#!/usr/bin/env bash
# Falsification for the web gate's bank sweep.
#
# A green sweep proves nothing until the same sweep is shown going red on a bank that is actually
# broken. Each case applies one real defect to a throwaway copy of `content/` and expects the sweep to
# name it — including a statement that steps outside the markdown subset, which is the defect that
# would otherwise render a page missing a construct instead of failing.
#
# Usage: bash tools/falsify-web-gate.sh
set -uo pipefail

src="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

cp -a "$src/content" "$work/content"
reset() { rm -rf "$work/content"; cp -a "$src/content" "$work/content"; }

run_sweep() { bun "$src/web/src/lib/gate-sweep.ts" "$work/content" >"$work/out" 2>&1; }

task() { ls "$work/content/tasks" | head -1; }

edit_json() { # <file> <python expression; the document is bound to both `task` and `doc`>
  python3 - "$1" "$2" <<'PY'
import json, sys
path, expr = sys.argv[1], sys.argv[2]
with open(path) as fh:
    doc = json.load(fh)
task = doc
exec(expr)
with open(path, "w") as fh:
    json.dump(doc, fh, ensure_ascii=False, indent=2)
PY
}

pass=0
fail=0

expect() { # <name> <expected exit: 0|1>
  local name="$1" expected="$2" got
  if run_sweep; then got=0; else got=1; fi
  if [ "$got" = "$expected" ]; then
    printf '  [ok]   %-52s sweep exit %s (expected %s)\n' "$name" "$got" "$expected"
    pass=$((pass + 1))
  else
    printf '  [FAIL] %-52s sweep exit %s (expected %s)\n' "$name" "$got" "$expected"
    sed -n '1,6p' "$work/out"
    fail=$((fail + 1))
  fi
}

echo "web gate falsification"

# 1. the honest bank sweeps clean
reset
expect "baseline bank" 0

# 2. a locale the task claims but does not ship
reset
rm "$work/content/tasks/$(task)/statement.th.md"
expect "statement missing for a claimed locale" 1

# 3. an example without its expected output
reset
examples="$work/content/tasks/$(task)/examples"
first="$(ls "$examples" | grep '\.in$' | head -1)"
rm "$examples/${first%.in}.out"
expect "example with no .out" 1

# 4. a task.json missing a field the screen renders
reset
edit_json "$work/content/tasks/$(task)/task.json" 'del task["limits"]'
expect "task missing its limits" 1

# 5. a topic the vocabulary does not define
reset
edit_json "$work/content/tasks/$(task)/task.json" 'task["topics"].append("topic-that-does-not-exist")'
expect "task tagged outside the vocabulary" 1

# 6. a statement using markdown outside the supported subset
reset
printf '\n[a link](https://example.com)\n' >>"$work/content/tasks/$(task)/statement.en.md"
expect "statement outside the markdown subset" 1

# 7. an empty bank must not read as a clean sweep
reset
rm -rf "$work/content/tasks"
expect "empty task bank" 1

printf '\n%s case(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
