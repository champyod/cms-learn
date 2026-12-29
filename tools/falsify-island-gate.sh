#!/usr/bin/env bash
# Proves the island gate can fail.
#
# "Disable the island and the form still submits" is only worth asserting if the assertion dies when the
# fallback does. Each case removes one thing the fallback needs and requires the gate to refuse it. The last
# case edits the generated bundle without rebuilding it, which is the stale asset a green tree would ship.
set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

pass=0
fail=0
ok() { printf '  [ok]   %s\n' "$1"; pass=$((pass + 1)); }
bad() { printf '  [!!]   %s — %s\n' "$1" "$2"; fail=$((fail + 1)); }

gate="$repo/tools/check-island-fallback.sh"
renderer="$repo/build/safety/services/gateway/cms_gateway_solver_html"

if bash "$gate" >/dev/null 2>&1; then
  ok "the shipped solver page passes"
else
  bad "the shipped solver page passes" "the gate refused the rendered solver page"
fi

if ! "$renderer" >"$work/solver.html" 2>"$work/render.log"; then
  bad "the shipped solver page renders" "the renderer failed: $(tail -3 "$work/render.log")"
  printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
  exit 1
fi
source_template="$work/solver.html"

# No textarea: the island has nothing to upgrade and the form has nothing to post.
sed 's/<textarea[^>]*name="source"[^>]*>/<div><\/div>/' "$source_template" >"$work/no-textarea.html"
if bash "$gate" "$work/no-textarea.html" >/dev/null 2>&1; then
  bad "a page without the source textarea is refused" "the gate accepted a form with no field"
else
  ok "a page without the source textarea is refused"
fi

# A GET form: it would put the whole submission in the URL. The plant edits the form that carries the
# source field, not the first form on the page — the level switch posts too, so a page-wide replacement
# would leave the submission form correct and test nothing.
sed 's|<form id="submission-form" method="post"|<form id="submission-form" method="get"|' \
  "$source_template" >"$work/get-form.html"
if bash "$gate" "$work/get-form.html" >/dev/null 2>&1; then
  bad "a form that does not post is refused" "the gate accepted method=get"
else
  ok "a form that does not post is refused"
fi

# A script inside the form: the submission would depend on JavaScript.
sed 's|<textarea|<script>void 0;</script><textarea|' "$source_template" >"$work/scripted.html"
if bash "$gate" "$work/scripted.html" >/dev/null 2>&1; then
  bad "a form that depends on a script is refused" "the gate accepted a scripted submission"
else
  ok "a form that depends on a script is refused"
fi

# The asset the gate compares against is generated, so the cases below stage a fresh build of it first.
assets="$work/assets"
if ! bun run "$repo/tools/build-island.ts" "$assets" >/dev/null 2>&1; then
  bad "a fresh island build is staged" "the builder produced no asset to test against"
  printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
  exit 1
fi

if bash "$gate" "$source_template" "$assets" >/dev/null 2>&1; then
  ok "a fresh island build passes the gate"
else
  bad "a fresh island build passes the gate" "the gate refused the builder's own output"
fi

# The page must load the island: without the script tag the mount point stays empty forever.
sed 's|<script src="/static/island.js"[^>]*></script>||' "$source_template" >"$work/no-island.html"
if bash "$gate" "$work/no-island.html" "$assets" >/dev/null 2>&1; then
  bad "a page that does not load the island is refused" "the gate accepted an island nothing mounts"
else
  ok "a page that does not load the island is refused"
fi

# Stale bundle: the source was edited and the committed output was not rebuilt.
printf '\n' >>"$assets/island.js"
if bash "$gate" "$source_template" "$assets" >/dev/null 2>&1; then
  bad "a stale island bundle is refused" "the gate accepted an asset the source does not produce"
else
  ok "a stale island bundle is refused"
fi

printf '\n%s assertion(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
