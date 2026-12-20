#!/usr/bin/env bash
# Proves the vocabulary gate can fail.
#
# The gate exists for the failures nothing else notices: a syllabus statement nobody mapped, an alias
# that means two things, a parent chain that loops, a Thai name with no provenance, a stored id that
# stopped resolving. Each case plants one of those in a throwaway copy and requires the line that names
# it — the gate exits non-zero on every violation at once, so a non-zero exit alone would not say which
# one it found.
#
# Usage: bash tools/falsify-vocab-gate.sh
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work"

for tool in bun; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    printf 'cannot be exercised: %s is not on PATH\n' "$tool" >&2
    exit 77
  fi
done

pass=0
fail=0

stage() {
  local dir="$1"
  rm -rf "$dir"
  mkdir -p "$dir/content" "$dir/tools"
  cp -a "$repo/seed" "$dir/seed"
  cp -a "$repo/tools/vocab" "$dir/tools/vocab"
  cp "$repo/content/topics.json" "$repo/content/tracks.json" "$dir/content/"
}

# case_of <name> <expected substring> <command> <mutation run inside the staged root>
case_of() {
  local name="$1" expect="$2" command="$3" mutate="$4"
  local dir="$work/$name" before after out rc
  stage "$dir"
  before="$(cd "$dir" && find . -type f -exec sha256sum {} + | sort | sha256sum)"
  ( cd "$dir" && eval "$mutate" ) || { printf 'SETUP FAILED  %s\n' "$name"; fail=$((fail + 1)); return; }
  after="$(cd "$dir" && find . -type f -exec sha256sum {} + | sort | sha256sum)"
  if [ "$before" = "$after" ]; then
    printf 'SETUP FAILED  %s — mutation changed nothing (stale pattern?)\n' "$name"
    fail=$((fail + 1))
    return
  fi
  out="$( cd "$dir" && eval "$command" 2>&1 )"
  rc=$?
  if [ "$rc" -eq 0 ]; then
    printf 'NOT CAUGHT    %s — the gate passed a broken vocabulary\n' "$name"
    fail=$((fail + 1))
  elif [[ "$out" != *"$expect"* ]]; then
    printf 'WRONG MESSAGE %s — expected "%s", got:\n%s\n' "$name" "$expect" "$out"
    fail=$((fail + 1))
  else
    printf 'caught        %s\n' "$name"
    pass=$((pass + 1))
  fi
}

# Each mutation edits the staged copy in place; bun keeps the JSON valid so the gate reaches the
# check under test instead of failing to parse the file.
# Each mutation edits the staged copy in place; bun keeps the JSON valid so the gate reaches the
# check under test instead of failing to parse the file.
plant_parent_cycle() {
  bun -e 'const fs = require("node:fs"); const path = "seed/vocab/vocabulary.json"; const vocabulary = JSON.parse(fs.readFileSync(path, "utf8")); const child = vocabulary.nodes.find((node) => node.parent !== null); for (const node of vocabulary.nodes) if (node.id === child.parent) node.parent = child.id; fs.writeFileSync(path, JSON.stringify(vocabulary, null, 2));'
}

plant_shared_alias() {
  bun -e 'const fs = require("node:fs"); const path = "seed/vocab/vocabulary.json"; const vocabulary = JSON.parse(fs.readFileSync(path, "utf8")); const [donor, receiver] = [vocabulary.nodes[0], vocabulary.nodes[1]]; receiver.aliases.push({ ...donor.aliases[0] }); fs.writeFileSync(path, JSON.stringify(vocabulary, null, 2));'
}

plant_unmapped_statement() {
  bun -e 'const fs = require("node:fs"); const path = "seed/vocab/mapping.json"; const mapping = JSON.parse(fs.readFileSync(path, "utf8")); delete mapping.mapped[Object.keys(mapping.mapped)[0]]; fs.writeFileSync(path, JSON.stringify(mapping, null, 2));'
}

plant_name_without_provenance() {
  bun -e 'const fs = require("node:fs"); const path = "seed/vocab/vocabulary.json"; const vocabulary = JSON.parse(fs.readFileSync(path, "utf8")); const node = vocabulary.nodes.find((n) => n.th !== null); node.th_source = null; fs.writeFileSync(path, JSON.stringify(vocabulary, null, 2));'
}

plant_stale_topic_id() {
  bun -e 'const fs = require("node:fs"); const path = "content/topics.json"; const document = JSON.parse(fs.readFileSync(path, "utf8")); document.topics[0].id = "no-such-topic"; fs.writeFileSync(path, JSON.stringify(document, null, 2));'
}

plant_unknown_stage_tag() {
  bun -e 'const fs = require("node:fs"); const path = "content/tracks.json"; const tracks = JSON.parse(fs.readFileSync(path, "utf8")); tracks.tracks[0].stages[0].tags.push("no-such-tag"); fs.writeFileSync(path, JSON.stringify(tracks, null, 2));'
}

# Control: an untouched copy must pass, or every case below is meaningless.
control="$work/control"
stage "$control"
if ( cd "$control" && bun run tools/vocab/gate.ts >/dev/null 2>&1 ); then
  printf 'behaved       control (an unmodified tree passes)\n'
  pass=$((pass + 1))
else
  printf 'BROKEN        control — the gate rejects a valid tree\n'
  fail=$((fail + 1))
fi

case_of "parent-cycle" "parent cycle" "bun run tools/vocab/gate.ts" plant_parent_cycle
case_of "alias-on-two-nodes" "is on both" "bun run tools/vocab/gate.ts" plant_shared_alias
case_of "statement-neither-mapped-nor-dropped" "is neither mapped nor dropped" \
  "bun run tools/vocab/gate.ts" plant_unmapped_statement
case_of "translation-without-provenance" "has no provenance" \
  "bun run tools/vocab/gate.ts" plant_name_without_provenance
case_of "topic-id-no-longer-resolves" 'id "no-such-topic" no longer resolves' \
  "bun run tools/vocab/gate.ts" plant_stale_topic_id
case_of "stage-tag-no-longer-resolves" 'tag "no-such-tag" does not resolve' \
  "bun run tools/vocab/gate.ts" plant_unknown_stage_tag

printf '\n%s case(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
