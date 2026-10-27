#!/usr/bin/env bash
# The web gate: compile, test, sweep the bank, build, then serve it and read the pages.
#
# Five steps because each catches a different class the others cannot see:
#   typecheck     — a missing dictionary key, a wrong prop, an unused symbol
#   unit tests    — the renderer, the reader, the dictionary and the submission contract
#   bank sweep    — every task × locale builds, and rendering loses no word
#   build         — the app compiles as a production image, not just as types
#   served pages  — the built app actually answers, in the right language, with the tokens applied
#
# Usage: bash tools/check-web.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
cd "$repo"

step() { printf '\n== %s\n' "$1"; }

step "typecheck"
( cd web && bunx tsc --noEmit )

step "unit tests"
bun test web/tests

step "bank sweep"
bun web/src/lib/gate-sweep.ts

step "production build"
( cd web && bunx next build )

step "served pages"
bash tools/smoke-web.sh

printf '\nweb gate — OK\n'
