#!/usr/bin/env bash
# Every task's cases must be what its own reference solution produces.
#
# The manifest is generated, like db/include/cms/db/tables.hpp: the verifier writes it, git compares it, and
# a mismatch fails the gate rather than being committed by accident. The falsification at the end points the
# verifier at a reference that produces nothing — the case must fail, because a verifier that accepts any
# output is a gate that proves nothing.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# Usage: check-verify.sh [<verifier> [<references-dir>]] checks and never writes; check-verify.sh --write
# is the only command that regenerates content/tasks/*/tests/manifest.json, and it says so when it runs.
write_manifests=0
if [ "${1:-}" = "--write" ]; then
  write_manifests=1
  shift
fi
verifier="${1:-$repo/build/safety/services/judge/cms_verify_task}"
references="${2:-$repo/build/safety/references}"

if [ ! -x "$verifier" ]; then
  echo "verify gate FAILED: no verifier at $verifier; build it with: cmake --build --preset safety" >&2
  exit 1
fi

pass=0
fail=0
mismatched=0
mismatched_tasks=""
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

tasks=0
for task_path in "$repo"/content/tasks/*/; do
  task="$(basename "$task_path")"
  [ -f "$task_path/task.json" ] || continue
  slug="${task//-/_}"
  reference="$references/ref_${slug}_main"
  # The manifest identifies the source this repository commits, not the binary this host built from it.
  identity="$task_path/solutions/main.cpp"
  if [ ! -x "$reference" ]; then
    bad "$task verified against its reference" "no reference executable at $reference"
    continue
  fi
  # A task's identity is the reference's bytes, not the path handed over, so the absolute path a caller has is the
  # one to pass: a manifest must not remember where the checkout sat.
  # The check compares and never writes: the verifier prints the manifest when --write is absent, so the
  # committed file is judged against that output and running the gate cannot change the tree it judges.
  if output="$("$verifier" "$task_path" "$reference" --identity "$identity" 2>&1)"; then
    committed="$task_path/tests/manifest.json"
    if diff -q <(printf '%s\n' "$output") "$committed" >/dev/null 2>&1; then
      ok "$task: $output"
      tasks=$((tasks + 1))
    else
      bad "$task verified against its reference" "the committed manifest is not what the reference produces"
      mismatched=$((mismatched + 1))
      mismatched_tasks="${mismatched_tasks}${mismatched_tasks:+, }${task}"
      diff -u "$committed" <(printf '%s\n' "$output") | head -20 | sed 's/^/    /'
    fi
  else
    bad "$task verified against its reference" "$output"
  fi
done

if [ "$write_manifests" -eq 1 ]; then
  # The one command allowed to touch the manifests, named as such in the usage above.
  for task_path in "$repo"/content/tasks/*/; do
    task="$(basename "$task_path")"
    [ -f "$task_path/task.json" ] || continue
    slug="${task//-/_}"
    "$verifier" "$task_path" "$references/ref_${slug}_main" \
      --identity "$task_path/solutions/main.cpp" --write >/dev/null 2>&1 \
      || { echo "  [!!] could not write the manifest for $task" >&2; exit 1; }
    echo "  wrote $task_path/tests/manifest.json"
  done
  exit 0
fi

[ "$tasks" -gt 0 ] && ok "$tasks task(s) were verified" || bad "at least one task was verified" "none"

# One reference, written two ways — absolute with a trailing separator, and relative from the repository root —
# must describe one task. The digest is the file's bytes; nothing about the spelling may reach the document. The
# verifier prints instead of writing when --write is absent.
absolute_manifest="$("$verifier" "$repo/content/tasks/range-sum-query/" "$references/ref_range_sum_query_main" --identity "$repo/content/tasks/range-sum-query/solutions/main.cpp" 2>&1)"
relative_manifest="$( cd "$repo" && "$verifier" "content/tasks/range-sum-query" \
  "${references#"$repo"/}/ref_range_sum_query_main" \
  --identity "content/tasks/range-sum-query/solutions/main.cpp" 2>&1 )"
if [ -n "$absolute_manifest" ] && [ "$absolute_manifest" = "$relative_manifest" ]; then
  ok "a reference's digest names its bytes, not the path it was found at"
else
  bad "a reference's digest names its bytes, not the path it was found at" \
      "the two spellings produced different manifests"
fi

# The summary reflects the comparison the loop already made: the verifier's own output against what is
# committed. It used to ask git whether the working tree matched the commit - a different question, and a
# vacuous one, because a manifest committed with a wrong digest leaves the working tree clean.
if [ "$mismatched" -eq 0 ]; then
  ok "every committed manifest is what the reference produces"
else
  bad "every committed manifest is what the reference produces" \
      "${mismatched} task(s) disagree: ${mismatched_tasks} (the diff above names the lines)"
fi

# The plan's E5.3 falsification: swap the reference for a program that prints nothing. A case whose expected
# output is not produced must be refused, not recorded.
if "$verifier" "$repo/content/tasks/range-sum-query" /bin/true >/dev/null 2>&1; then
  bad "a reference that produces nothing is refused" "the verifier accepted it"
else
  ok "a reference that produces nothing is refused"
fi

if "$verifier" "$repo/content/tasks/range-sum-query" /bin/false >/dev/null 2>&1; then
  bad "a reference that fails is refused" "the verifier accepted it"
else
  ok "a reference that fails is refused"
fi

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
