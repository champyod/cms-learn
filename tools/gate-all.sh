#!/usr/bin/env bash
# The full tier in one pass: every stage runs unless a stage it declared as a prerequisite failed.
#
# The previous tier chained its stages with &&, so the first failure hid every later stage: a reader could
# not tell a stage that would fail from one that was never attempted. Here each stage declares the stages it
# needs ("name|dependency,..."), the runner records passed / failed / not run, and the summary at the end
# prints all three. A stage that needs nothing from a failed stage still runs and reports its own state.
#
# Exit: non-zero when any stage failed; zero only when every stage passed.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo" || exit 1

# name|prerequisites. Anything that reads build/safety needs gate:cpp, the stage that configures and builds it.
STAGES=(
  "gate|"
  "gate:deploy|"
  "gate:cpp|"
  "check:pm|"
  "check:pm:falsify|"
  "falsify:runner-selfcheck|"
  "check:cli|"
  "check:cli:falsify|"
  "check:db|"
  "check:db:falsify|"
  "check:restore|"
  "check:restore:falsify|"
  "check:content:db|gate:cpp"
  "falsify:content-db|gate:cpp"
  "check:unseen|gate:cpp"
  "falsify:unseen|gate:cpp"
  "check:objects|gate:cpp"
  "check:objects:falsify|gate:cpp"
  "check:verify|gate:cpp"
  "check:templates|"
  "falsify:templates|"
  "check:island|"
  "falsify:island|"
  "check:settings|"
  "falsify:settings|"
  "check:catalogue|"
  "check:generator|gate:cpp"
  "falsify:generator|gate:cpp"
  "check:brief-leak|"
  "check:brief-leak:falsify|"
  "check:algo-leak|"
  "check:algo-leak:falsify|"
  "check:publish|gate:cpp"
  "falsify:publish|gate:cpp"
  "check:pipeline|gate:cpp"
  "check:pipeline:falsify|gate:cpp"
  "check:isolation|"
  "check:isolation:falsify|"
  "check:security|"
  "check:security:falsify|"
  "check:render|gate:cpp"
  "falsify:render|gate:cpp"
  "check:scaffold|"
  "check:visibility|gate:cpp"
  "check:visibility:falsify|gate:cpp"
  "check:judge|gate:cpp"
  "check:judge:falsify|gate:cpp"
  "check:claim|"
  "falsify:claim|"
  "check:live|gate:cpp"
  "check:live:falsify|gate:cpp"
)

# The stages as tools/check-gate-reach.ts reads them: each name below is one the runner executes above.
# bun run gate, bun run gate:deploy, bun run gate:cpp, bun run check:pm, bun run check:pm:falsify,
# bun run falsify:runner-selfcheck, bun run check:cli, bun run check:cli:falsify, bun run check:db,
# bun run check:db:falsify, bun run check:restore, bun run check:restore:falsify, bun run check:content:db, bun run falsify:content-db, bun run check:unseen,
# bun run falsify:unseen, bun run check:objects, bun run check:objects:falsify, bun run check:verify,
# bun run check:templates, bun run falsify:templates, bun run check:island, bun run falsify:island,
# bun run check:settings, bun run falsify:settings, bun run check:catalogue, bun run check:generator,
# bun run falsify:generator, bun run check:brief-leak, bun run check:brief-leak:falsify, bun run check:algo-leak,
# bun run check:algo-leak:falsify, bun run check:publish, bun run falsify:publish, bun run check:pipeline,
# bun run check:pipeline:falsify, bun run check:isolation, bun run check:isolation:falsify, bun run check:security,
# bun run check:security:falsify, bun run check:render, bun run falsify:render, bun run check:scaffold,
# bun run check:visibility, bun run check:visibility:falsify, bun run check:judge, bun run check:judge:falsify,
# bun run check:claim, bun run falsify:claim, bun run check:live, bun run check:live:falsify

declare -A state
passed=0
failed=0
refused=0
not_run=0

for entry in "${STAGES[@]}"; do
  name="${entry%%|*}"
  deps="${entry#*|}"
  blocker=""
  if [ -n "$deps" ]; then
    IFS=',' read -ra required <<<"$deps"
    for dep in "${required[@]}"; do
      case "${state[$dep]:-}" in
        passed) ;;
        failed)
          blocker="needs $dep, which failed"
          break
          ;;
        "not run")
          blocker="needs $dep, which was not run"
          break
          ;;
        *)
          blocker="needs $dep, which is missing from the tier"
          break
          ;;
      esac
    done
  fi
  if [ -n "$blocker" ]; then
    state[$name]="not run"
    not_run=$((not_run + 1))
    printf '  NOT RUN  %s — %s\n' "$name" "$blocker"
    continue
  fi

  printf '\n── %s\n' "$name"
  bun run "$name"
  rc=$?
  if [ "$rc" -eq 0 ]; then
    state[$name]="passed"
    passed=$((passed + 1))
    printf '  PASSED   %s\n' "$name"
  elif [ "$rc" -eq 2 ]; then
    state[$name]="refused"
    refused=$((refused + 1))
    printf '  REFUSED  %s — a prerequisite is missing; the sentence above names it\n' "$name"
  else
    state[$name]="failed"
    failed=$((failed + 1))
    printf '  FAILED   %s\n' "$name"
  fi
done

printf '\n══ gate:all — %d passed, %d failed, %d refused, %d not run\n' "$passed" "$failed" "$refused" "$not_run"
for entry in "${STAGES[@]}"; do
  name="${entry%%|*}"
  printf '  %-7s %s\n' "${state[$name]}" "$name"
done

if [ "$failed" -gt 0 ] || [ "$refused" -gt 0 ]; then
  exit 1
fi
exit 0
