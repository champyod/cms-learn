#!/usr/bin/env bash
# Scaffold gate.
#
# At this stage the workspace is headers, one crate and two dependency manifests, so the defects that
# matter are a header that compiles only because something else was included first, a manifest the
# build silently disagrees with, and an overlay port nothing depends on. The gate compiles every
# header on its own, validates the manifests against the overlay ports they name, configures the
# workspace, and finishes by planting the defect the first check exists to catch, so a green run
# proves the check discriminates rather than merely passing.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

CXX="${CXX:-g++}"
include_dirs=("$repo/core/include" "$repo/db/include")

# A third-party header is self-contained only with the dependency tree on the include path.
vcpkg_include=""
for candidate in "$repo"/build/vcpkg_installed/*/include "$repo"/vcpkg_installed/*/include; do
  if [ -d "$candidate" ]; then
    vcpkg_include="$candidate"
    break
  fi
done
extra_includes=()
if [ -n "$vcpkg_include" ]; then
  extra_includes=(-I"$vcpkg_include")
  # core/include/cms/testing/live_database.hpp compiles against catch2; a tree without it is an install
  # gap, not a header defect, so it is refused by name before any header is compiled.
  if [ ! -f "$vcpkg_include/catch2/catch_test_macros.hpp" ]; then
    printf 'scaffold gate REFUSED: the test library is not installed — core/include/cms/testing/live_database.hpp includes <catch2/catch_test_macros.hpp> and %s has no catch2; install it with: vcpkg install catch2 --triplet x64-linux\n' "$vcpkg_include" >&2
    exit 2
  fi
  # The workspace configure links the object store, so core/CMakeLists.txt calls find_package(AWSSDK): a
  # vcpkg tree without the SDK is an install gap, not a broken workspace.
  vcpkg_prefix="$(dirname "$vcpkg_include")"
  if ! find "$vcpkg_prefix/share" -maxdepth 2 -name 'AWSSDKConfig.cmake' -print -quit 2>/dev/null | grep -q .; then
    printf 'scaffold gate REFUSED: the object-store SDK is not installed — core/CMakeLists.txt calls find_package(AWSSDK) and %s has no AWSSDKConfig.cmake; install it with: vcpkg install aws-sdk-cpp --triplet x64-linux (or set VCPKG_ROOT and configure once so the manifest installs it)\n' "$vcpkg_prefix" >&2
    exit 2
  fi
fi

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
note "dependencies: ${vcpkg_include:-not installed}"
header_count=0
while IFS= read -r header; do
  if ! compile_header "$header"; then
    if [ -z "$vcpkg_include" ]; then
      printf 'scaffold gate REFUSED: %s needs a third-party header and no vcpkg tree exists — install one with: vcpkg install --triplet x64-linux\n' "$header" >&2
      exit 2
    fi
    fail "$header does not compile on its own"
  fi
  header_count=$((header_count + 1))
done < <(find "${include_dirs[@]}" -name '*.hpp' | sort)
[ "$header_count" -gt 0 ] || fail "no headers were compiled"
note "$header_count headers"

note "manifests and overlay ports agree"
bun run - "$repo" <<'JS'
import { readFileSync, readdirSync, statSync } from "node:fs";
import { join } from "node:path";
const repo = process.argv[2];
for (const name of ["api/vcpkg.json", "api/vcpkg-configuration.json", "package.json"]) {
  try { JSON.parse(readFileSync(join(repo, name), "utf8")); }
  catch (error) { console.error(name + " is not valid JSON: " + error.message); process.exit(1); }
}
const manifest = JSON.parse(readFileSync(join(repo, "api/vcpkg.json"), "utf8"));
const declared = new Set(manifest.dependencies.map((entry) => (typeof entry === "string" ? entry : entry.name)));
const portsDir = join(repo, "vcpkg-ports");
const ports = readdirSync(portsDir).filter((name) => statSync(join(portsDir, name)).isDirectory()).sort();
if (ports.length === 0) { console.error("vcpkg-configuration.json names an overlay directory with no ports"); process.exit(1); }
for (const port of ports) {
  const specPath = join(portsDir, port, "vcpkg.json");
  const portfilePath = join(portsDir, port, "portfile.cmake");
  for (const [required, name] of [[specPath, "vcpkg.json"], [portfilePath, "portfile.cmake"]]) {
    try { statSync(required); } catch { console.error("overlay port " + port + " is missing " + name); process.exit(1); }
  }
  const spec = JSON.parse(readFileSync(specPath, "utf8"));
  const version = spec["version-semver"] || spec.version || spec["version-string"];
  if (!version) { console.error("overlay port " + port + " declares no version"); process.exit(1); }
  const digests = readFileSync(portfilePath, "utf8").match(/\b[0-9a-f]{128}\b/g);
  if (!digests) { console.error("overlay port " + port + " has no source digest in its portfile"); process.exit(1); }
  if (!declared.has(port)) { console.error("overlay port " + port + " is not a dependency of the workspace"); process.exit(1); }
}
const configuration = JSON.parse(readFileSync(join(repo, "api/vcpkg-configuration.json"), "utf8"));
const baseline = (configuration["default-registry"] || {}).baseline || "";
if (!/^[0-9a-f]{40}$/.test(baseline)) { console.error("the default registry baseline is not a commit id"); process.exit(1); }
console.log("  " + ports.length + " overlay port(s), baseline " + baseline.slice(0, 12));
JS

note "the workspace configures"
generator=()
if command -v ninja >/dev/null; then
  generator=(-G Ninja)
fi
# Core links the object store, so its AWSSDK package comes from the vcpkg tree; a bare configure without
# the toolchain and the manifest's installed packages fails at find_package, not at the scaffold.
"${CMAKE:-cmake}" -S "$repo" -B "$work/build" "${generator[@]}" \
  -DCMAKE_BUILD_TYPE=Release -DCMS_BUILD_TESTS=OFF -DCMS_WITH_API=OFF -DCMS_WITH_JUDGE=OFF \
  -DCMAKE_TOOLCHAIN_FILE="$repo/cmake/vcpkg-toolchain.cmake" \
  -DVCPKG_MANIFEST_DIR="$repo/api" \
  -DVCPKG_INSTALLED_DIR="$repo/build/vcpkg_installed" \
  -DVCPKG_MANIFEST_FEATURES=tests \
  >/dev/null || fail "cmake could not configure the workspace"

if command -v cargo >/dev/null; then
  note "the CLI crate is well formed"
  "${CARGO:-cargo}" metadata --no-deps --format-version 1 --manifest-path "$repo/Cargo.toml" \
    >/dev/null || fail "Cargo.toml is not a valid workspace"
  if command -v rustfmt >/dev/null; then
    "${CARGO:-cargo}" fmt --check --manifest-path "$repo/Cargo.toml" \
      || fail "the crate is not formatted"
  fi
fi

note "falsification: a header that needs an include must fail"
cat > "$work/broken.hpp" <<'CPP'
#pragma once

inline std::string missing_include() { return {}; }
CPP
if compile_header "$work/broken.hpp" 2>/dev/null; then
  fail "a header using std::string without <string> compiled; the check proves nothing"
fi

printf 'scaffold gate: OK\n'
