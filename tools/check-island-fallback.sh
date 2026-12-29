#!/usr/bin/env bash
# The submission form must work without the editor island, and the island it loads must be current.
#
# The page is rendered by the gateway's solver CLI (cms_gateway_solver_html), so the gate reads the real
# rendered HTML. The island improves the textarea; it is not what makes the form post. That has to be a
# property of the rendered page, not a promise: this gate requires a `method="post"` submission form with a
# `source` textarea inside it and a submit button, and requires that no script tag is on the submission path.
# It also requires that the page loads the island asset, that the asset carries its licence text, and that
# the committed bundle is exactly what web/island/ builds — a stale bundle is an island that never upgrades
# while every other check is green.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
renderer="${ISLAND_RENDERER:-$repo/build/safety/services/gateway/cms_gateway_solver_html}"
template="${1:-}"
assets="${2:-$repo/web/public}"

fail() { printf 'island gate FAILED: %s\n' "$*" >&2; exit 1; }

if [ -z "$template" ]; then
  [ -x "$renderer" ] \
    || fail "no solver renderer at $renderer; build it with: cmake --build --preset safety --target cms_gateway_solver_html"
  work="$(mktemp -d)"
  trap 'rm -rf "$work"' EXIT
  template="$work/solver.html"
  "$renderer" >"$template" 2>"$work/render.log" \
    || fail "the solver renderer failed: $(tail -3 "$work/render.log")"
fi
[ -f "$template" ] || fail "no solver page at $template"
[ -s "$template" ] || fail "the solver page is empty"

# The page carries more than one form — the level switch posts too — so every rule below reads the one
# form that actually submits the task: the form carrying the source textarea. A page-wide search would
# accept a submission form whose own method is get because another form on the page posts. The form is
# read as a whole block because the starter source inside the textarea spans several lines.
submission="$(sed -e 's|<form|\n<form|g' -e 's|</form>|</form>\n|g' "$template" | awk '
  /<form/ { open = 1; block = "" }
  open { block = block $0 "\n" }
  /<\/form>/ { if (open && block ~ /name="source"/) { printf "%s", block; exit } open = 0 }
')"
[ -n "$submission" ] || fail "the task page has no form that carries the source textarea"

printf '%s' "$submission" | grep -qE '<form[^>]*id="submission-form"' \
  || fail "the submission form that carries the source textarea is not the gateway submission form"
printf '%s' "$submission" | grep -qE '<form[^>]*method="post"' \
  || fail "the submission form that carries the source textarea does not post"
printf '%s' "$submission" | grep -qE '<textarea[^>]*name="source"' \
  || fail "the submission form has no source textarea"
printf '%s' "$submission" | grep -qE '<div[^>]*data-island="editor"[^>]*data-field="source"' \
  || fail "the submission form has no editor island mount point for the source textarea"
printf '%s' "$submission" | grep -qE '<button[^>]*type="submit"' \
  || fail "the submission form has no submit button"
# The island is markup and a script; if the submission depended on a script, this would be the place it
# showed. Only the submission form's markup counts, not a script in the page head.
if printf '%s' "$submission" | grep -q '<script'; then
  fail "the submission form depends on a script"
fi

grep -q 'src="/static/island.js"' "$template" \
  || fail "the task page does not load /static/island.js"

[ -f "$assets/island.js" ] || fail "no island bundle at $assets/island.js"
[ -f "$assets/island.LICENSE.txt" ] || fail "the island bundle has no licence text beside it"

bun run "$repo/tools/build-island.ts" --check "$assets" \
  || fail "the committed island asset is not what web/island/ builds; run: bun run tools/build-island.ts"

printf 'island gate: OK — the form posts a plain textarea, and the island asset is current\n'
