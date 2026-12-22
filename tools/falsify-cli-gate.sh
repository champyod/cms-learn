#!/usr/bin/env bash
# Proves tools/check-cli.sh catches retired Rust manifests and forbidden database dependencies.
#
# Usage: bash tools/falsify-cli-gate.sh
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
scratch_base="${TMPDIR:-$HOME/.cache/cms-learn-tmp}"
mkdir -p "$scratch_base"
work="$(mktemp -d "$scratch_base/cms-cli-falsify.XXXXXX")"
cleanup() { rm -rf "$work"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

pass=0
fail=0

stage() {
  local dir="$1"
  rm -rf "$dir"
  mkdir -p "$dir/tools"
  cp -a "$repo/cmsctl" "$dir/cmsctl"
  cp "$repo/tools/check-cli.sh" "$dir/tools/check-cli.sh"
}

case_of() {
  local name="$1" expect="$2" mutate="$3"
  local dir="$work/$name" before after out rc
  stage "$dir"
  before="$(cd "$dir" && find . -type f -exec sha256sum {} + | sort | sha256sum)"
  ( cd "$dir" && eval "$mutate" ) || { printf 'SETUP FAILED  %s\n' "$name"; fail=$((fail + 1)); return; }
  after="$(cd "$dir" && find . -type f -exec sha256sum {} + | sort | sha256sum)"
  if [ "$before" = "$after" ]; then
    printf 'SETUP FAILED  %s - mutation changed nothing\n' "$name"
    fail=$((fail + 1))
    return
  fi
  if out="$(CMS_CLI_REPO_ROOT="$dir" bash "$repo/tools/check-cli.sh" 2>&1)"; then
    rc=0
  else
    rc=$?
  fi
  if [ "$rc" -eq 0 ]; then
    printf 'NOT CAUGHT    %s - gate passed a broken tree\n' "$name"
    fail=$((fail + 1))
  elif [[ "$out" != *"$expect"* ]]; then
    printf 'WRONG MESSAGE %s - expected "%s", got:\n%s\n' "$name" "$expect" "$out"
    fail=$((fail + 1))
  else
    printf 'caught        %s\n' "$name"
    pass=$((pass + 1))
  fi
}

control="$work/control"
stage "$control"
if CMS_CLI_REPO_ROOT="$control" bash "$repo/tools/check-cli.sh" >/dev/null 2>&1; then
  printf 'behaved       control (clean C++26 cmsctl passes)\n'
  pass=$((pass + 1))
else
  printf 'BROKEN        control - gate rejects a clean tree\n'
  CMS_CLI_REPO_ROOT="$control" bash "$repo/tools/check-cli.sh" >&2 || true
  fail=$((fail + 1))
fi

case_of "reintroduced-cargo-toml" "retired Rust artifact present: cmsctl/Cargo.toml" \
  "printf '[package]\nname = \"cmsctl\"\n' > cmsctl/Cargo.toml"

case_of "cmake-links-wave1-db" "cmsctl/CMakeLists.txt references a forbidden database dependency" \
  "printf '\ntarget_link_libraries(cmsctl PRIVATE cms::wave1_db libpq)\n' >> cmsctl/CMakeLists.txt"

case_of "source-includes-libpq" "cmsctl/src/main.cpp references a forbidden database dependency" \
  "sed -i '1i #include <libpq-fe.h>' cmsctl/src/main.cpp"

printf '\n%s case(s) behaved, %s did not\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
