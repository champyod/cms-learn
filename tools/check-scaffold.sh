#!/usr/bin/env bash
# Scaffold gate.
#
# At this stage the workspace is headers and the workspace manifest, so the defects that matter are a
# header that compiles only because something else was included first and a manifest the build silently
# disagrees with. The gate compiles every header on its own, validates the manifest, configures the
# workspace, and finishes by planting the defect the first check exists to catch, so a green run proves
# the check discriminates rather than merely passing.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

CXX="${CXX:-g++}"
include_dirs=("$repo/core/include" "$repo/db/include")

# A third-party header is self-contained only with the pinned source-dependency prefix on the include path.
deps_prefix=""
prefixes=()
if [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
  IFS=':' read -r -a prefixes <<<"$CMAKE_PREFIX_PATH"
fi
prefixes+=(/usr/local /usr)
for candidate in "${prefixes[@]}"; do
  if [ -f "$candidate/include/catch2/catch_test_macros.hpp" ]; then
    deps_prefix="$candidate"
    break
  fi
done
extra_includes=()
if [ -n "$deps_prefix" ]; then
  extra_includes=(-I"$deps_prefix/include")
else
  printf 'scaffold gate REFUSED: the test library is not installed — core/include/cms/testing/live_database.hpp includes <catch2/catch_test_macros.hpp> and no prefix in CMAKE_PREFIX_PATH, /usr/local or /usr has catch2; install the pinned source dependencies with: bash tools/bench/supply-chain/install-source-deps.sh [prefix] (or point CMAKE_PREFIX_PATH at the prefix)\n' >&2
  exit 2
fi
if command -v pkg-config >/dev/null 2>&1; then
  while IFS= read -r flag; do
    [ -n "$flag" ] && extra_includes+=("$flag")
  done < <(pkg-config --cflags-only-I libpq jsoncpp 2>/dev/null | tr ' ' '\n' || true)
fi
for system_include in /usr/include/postgresql /usr/include/jsoncpp; do
  [ -d "$system_include" ] && extra_includes+=(-I"$system_include")
done

fail() { printf 'scaffold gate FAILED: %s\n' "$*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }

compile_header() {
  printf '#include "%s"\n' "$1" > "$work/header.cpp"
  local includes=()
  for dir in "${include_dirs[@]}"; do
    includes+=(-I"$dir")
  done
  "$CXX" -std=c++26 -fsyntax-only "${includes[@]}" "${extra_includes[@]}" "$work/header.cpp"
}

note "every header compiles without a prior include"
for include_dir in "${include_dirs[@]}"; do
  [ -d "$include_dir" ] || fail "no $include_dir directory"
done
note "dependencies: ${deps_prefix}/include"
header_count=0
while IFS= read -r header; do
  if ! compile_header "$header"; then
    fail "$header does not compile on its own"
  fi
  header_count=$((header_count + 1))
done < <(find "${include_dirs[@]}" -name '*.hpp' | sort)
[ "$header_count" -gt 0 ] || fail "no headers were compiled"
note "$header_count headers"

note "the workspace manifest parses"
bun run - "$repo" <<'JS'
import { readFileSync } from "node:fs";
import { join } from "node:path";
const repo = process.argv[2];
for (const name of ["package.json", "tools/bench/supply-chain/pins.json"]) {
  try { JSON.parse(readFileSync(join(repo, name), "utf8")); }
  catch (error) { console.error(name + " is not valid JSON: " + error.message); process.exit(1); }
}
console.log("  package.json and pins.json parse");
JS

note "the workspace configures"
generator=()
if command -v ninja >/dev/null; then
  generator=(-G Ninja)
fi
# The pinned source dependencies live in the prefix the build is pointed at.
"${CMAKE:-cmake}" -S "$repo" -B "$work/build" "${generator[@]}" \
  -DCMAKE_BUILD_TYPE=Release -DCMS_BUILD_TESTS=OFF \
  -DCMAKE_PREFIX_PATH="$deps_prefix" \
  >/dev/null || fail "cmake could not configure the workspace"

note "the C++26 CLI target stays free of Rust manifests and database drivers"
bash "$repo/tools/check-cli.sh" >/dev/null || fail "check-cli.sh failed"

note "falsification: a header that needs an include must fail"
cat > "$work/broken.hpp" <<'CPP'
#pragma once

inline std::string missing_include() { return {}; }
CPP
if compile_header "$work/broken.hpp" 2>/dev/null; then
  fail "a header using std::string without <string> compiled; the check proves nothing"
fi

printf 'scaffold gate: OK\n'
