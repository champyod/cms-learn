#!/usr/bin/env bash
# The control client must remain pure C++26 with zero Rust manifests and zero database driver links.
#
# cmsctl talks exclusively to the admin Unix domain socket where authority is checked. Keeping
# libpq and database layer targets out of cmsctl ensures no future edit can bypass the server.
set -euo pipefail

default_repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
repo="${CMS_CLI_REPO_ROOT:-$default_repo}"
cmsctl_dir="$repo/cmsctl"
cmake_file="$cmsctl_dir/CMakeLists.txt"

note() { printf '  %s\n' "$*"; }
fail() { printf 'cli gate FAILED: %s\n' "$*" >&2; exit 1; }

note "zero Rust manifests or lockfiles at repo root and cmsctl/"
for rust_file in "$repo/Cargo.toml" "$repo/Cargo.lock" "$cmsctl_dir/Cargo.toml" "$cmsctl_dir/Cargo.lock"; do
  if [ -e "$rust_file" ]; then
    fail "retired Rust artifact present: ${rust_file#"$repo"/}"
  fi
done

[ -f "$cmake_file" ] || fail "cmsctl/CMakeLists.txt is missing"

CMAKE_FORBIDDEN='libpq|cms::wave1_db|cms::db|pq_pool|PQconnectdb|PostgreSQL'
note "cmsctl/CMakeLists.txt references zero database drivers or targets"
if grep -Eq "($CMAKE_FORBIDDEN)" "$cmake_file"; then
  match="$(grep -E "($CMAKE_FORBIDDEN)" "$cmake_file" | head -1)"
  fail "cmsctl/CMakeLists.txt references a forbidden database dependency: $match"
fi

SRC_FORBIDDEN='libpq-fe\.h|libpq|cms::wave1_db|cms::db|pq_pool|PQconnectdb|PQexecParams'
note "cmsctl sources and headers reference zero database headers or symbols"
while IFS= read -r -d '' src_file; do
  if grep -Eq "($SRC_FORBIDDEN)" "$src_file"; then
    match="$(grep -E "($SRC_FORBIDDEN)" "$src_file" | head -1)"
    fail "${src_file#"$repo"/} references a forbidden database dependency: $match"
  fi
done < <(find "$cmsctl_dir" -type f \( -name '*.hpp' -o -name '*.h' -o -name '*.cpp' -o -name '*.cc' \) -print0)

binary_path="${CMS_CTL_BINARY:-}"
if [ -n "$binary_path" ] && [ ! -f "$binary_path" ]; then
  fail "CMS_CTL_BINARY is set but does not exist: $binary_path"
fi
if [ -z "$binary_path" ] && [ -n "${CMS_WAVE1_BUILD_DIR:-}" ]; then
  binary_path="$CMS_WAVE1_BUILD_DIR/cmsctl/cmsctl"
fi
if [ -n "$binary_path" ] && [ -f "$binary_path" ]; then
  command -v ldd >/dev/null 2>&1 || fail "ldd is required to verify linked libraries of $binary_path"
  note "linked cmsctl binary carries zero libpq dependency"
  if ! ldd_out="$(ldd "$binary_path" 2>&1)"; then
    fail "ldd failed on $binary_path: $ldd_out"
  fi
  if printf '%s\n' "$ldd_out" | grep -Eiq 'libpq'; then
    match="$(printf '%s\n' "$ldd_out" | grep -Ei 'libpq' | head -1)"
    fail "cmsctl binary links against libpq: $match"
  fi
fi

printf 'cli gate: OK\n'
