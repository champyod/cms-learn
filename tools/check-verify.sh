#!/usr/bin/env bash
# Every task's cases must be what its own reference solution produces.
#
# The manifest is generated, like db/include/cms/db/tables.hpp: the verifier writes it, git compares it, and
# a mismatch fails the gate rather than being committed by accident. The falsification at the end points the
# verifier at a reference that produces nothing — the case must fail, because a verifier that accepts any
# output is a gate that proves nothing.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
verifier="${1:-$repo/build/safety/judge/cms_verify_task}"
references="${2:-$repo/build/safety/references}"

if [ ! -x "$verifier" ]; then
  echo "verify gate FAILED: no verifier at $verifier; build it with: cmake --build --preset safety" >&2
  exit 1
fi

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

tasks=0
for task_path in "$repo"/content/tasks/*/; do
  task="$(basename "$task_path")"
  [ -f "$task_path/task.json" ] || continue
  slug="${task//-/_}"
  # The identity is the reference's bytes, and those bytes are the source this repository commits, not the
  # binary a host happened to build from it. A digest over built bytes is a fact about the compiler that
  # produced it, which is why both manifests drifted on CI while every other field agreed.
  reference="$task_path/solutions/main.cpp"
  if [ ! -f "$reference" ]; then
    bad "$task verified against its reference" "no reference executable at $reference"
    continue
  fi
  # A task's identity is the reference's bytes, not the path handed over, so the absolute path a caller has is the
  # one to pass: a manifest must not remember where the checkout sat.
  if output="$("$verifier" "$task_path" "$reference" --write 2>&1)"; then
    ok "$task: $output"
    tasks=$((tasks + 1))
  else
    bad "$task verified against its reference" "$output"
  fi
done

[ "$tasks" -gt 0 ] && ok "$tasks task(s) were verified" || bad "at least one task was verified" "none"

# One reference, written two ways — absolute with a trailing separator, and relative from the repository root —
# must describe one task. The digest is the file's bytes; nothing about the spelling may reach the document. The
# verifier prints instead of writing when --write is absent.
absolute_manifest="$("$verifier" "$repo/content/tasks/range-sum-query/" "$repo/content/tasks/range-sum-query/solutions/main.cpp" 2>&1)"
relative_manifest="$( cd "$repo" && "$verifier" "content/tasks/range-sum-query" \
  "${references#"$repo"/}/ref_range_sum_query_main" 2>&1 )"
if [ -n "$absolute_manifest" ] && [ "$absolute_manifest" = "$relative_manifest" ]; then
  ok "a reference's digest names its bytes, not the path it was found at"
else
  bad "a reference's digest names its bytes, not the path it was found at" \
      "the two spellings produced different manifests"
fi

if git -C "$repo" diff --quiet -- 'content/tasks/*/tests/manifest.json'; then
  ok "every committed manifest is what the reference produces"
else
  # A summary named how many files drifted and never which ones or how, which left the next reader to
  # regenerate blindly. The names and the diff are the reason.
  printf '  the manifests that drifted:\n'
  git -C "$repo" diff --stat -- 'content/tasks/*/tests/manifest.json' | sed 's/^/    /'
  git -C "$repo" diff -- 'content/tasks/*/tests/manifest.json' | head -40 | sed 's/^/    /'
  bad "every committed manifest is what the reference produces" "see the diff above"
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
