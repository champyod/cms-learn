#!/usr/bin/env bash
# The one stage runner both tiers use. A stage is "key|label|prerequisites|command":
#   key            what other stages name in their prerequisites
#   label          what the summary prints
#   prerequisites  comma-separated keys that must have passed before this stage runs
#   command        the shell command to run; empty means `bun run <key>`
#
# Every stage runs unless a declared prerequisite failed, was refused, or was itself not run; the end prints
# passed / failed / refused / not run for all of them, so one blocked stage cannot hide the rest. Exit is zero
# only when every stage passed, and non-zero when any failed, any refused, or none ran.
#
# Usage: gate-stages.sh <tier label> "<key|label|prerequisites|command>" ...
#   STAGES_FOOTER  optional text printed after the summary (the fast tier's "what it leaves to the nightly proof")
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo" || exit 1

label="${1:?usage: gate-stages.sh <tier label> <key|label|prerequisites|command>...}"
shift
[ "$#" -gt 0 ] || { printf 'gate-stages: %s declares no stage\n' "$label" >&2; exit 1; }

declare -A state
passed=0
failed=0
refused=0
not_run=0

for entry in "$@"; do
  IFS='|' read -r key name deps command <<<"$entry"
  if [ -z "$key" ] || [ -z "$name" ]; then
    printf 'gate-stages: malformed stage "%s" in %s\n' "$entry" "$label" >&2
    exit 1
  fi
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
        refused)
          blocker="needs $dep, which refused for a missing prerequisite"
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
    state[$key]="not run"
    not_run=$((not_run + 1))
    printf '  NOT RUN  %s — %s\n' "$name" "$blocker"
    continue
  fi

  printf '\n── %s\n' "$name"
  if [ -z "$command" ]; then
    command="bun run $key"
  fi
  bash -c "$command"
  rc=$?
  if [ "$rc" -eq 0 ]; then
    state[$key]="passed"
    passed=$((passed + 1))
    printf '  PASSED   %s\n' "$name"
  elif [ "$rc" -eq 2 ]; then
    state[$key]="refused"
    refused=$((refused + 1))
    printf '  REFUSED  %s — a prerequisite is missing; the sentence above names it\n' "$name"
  else
    state[$key]="failed"
    failed=$((failed + 1))
    printf '  FAILED   %s\n' "$name"
  fi
done

total=$#
printf '\n══ %s — %d passed, %d failed, %d refused, %d not run\n' "$label" "$passed" "$failed" "$refused" "$not_run"
for entry in "$@"; do
  IFS='|' read -r key name _ _ <<<"$entry"
  printf '  %-7s %s\n' "${state[$key]}" "$name"
done

if [ -n "${STAGES_FOOTER:-}" ]; then
  printf '\n%s\n' "$STAGES_FOOTER"
fi

if [ "$passed" -eq "$total" ]; then
  exit 0
fi
exit 1
