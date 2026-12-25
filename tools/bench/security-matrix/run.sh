#!/usr/bin/env bash
# The five-language nsjail + Kafel security matrix.
#
# Always runs the static contract (tools/bench/security-matrix/check.ts): five families x five attacks,
# default-deny Kafel policies that never allow network egress, escape, ptrace or symlink syscalls, and
# rendered nsjail configs that keep clone_newnet, a read-only rootfs, a bounded /work scratch, MiB
# rlimits enforced under the VALUE type, a toolchain PATH/TMPDIR/HOME and cgroup v2 caps. With
# --static-only it stops there and exits 0 or 1.
#
# Without --static-only it then runs every cell live (tools/bench/security-matrix/live.ts). A runner
# without nsjail, cgroup v2, user namespaces or the five toolchains exits 77 with the exact missing
# prerequisites: a blocked run is neither a pass nor a failure, and --require-all turns it into exit 1.
# On a GitHub-hosted runner the live half runs through ci-runner.sh, inside an ephemeral
# `--privileged --cgroupns=host` container built from the pinned toolchain/nsjail recipe.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
static_only=0
require_all=0
for arg in "$@"; do
  case "$arg" in
    --static-only) static_only=1 ;;
    --require-all) require_all=1 ;;
    *) echo "security-matrix: unknown argument $arg (usage: run.sh [--static-only] [--require-all])" >&2; exit 2 ;;
  esac
done

bun run "$dir/check.ts" --root "$root" || exit 1
if [ "$static_only" -eq 1 ]; then
  echo "security-matrix static contract: OK"
  exit 0
fi
if [ "$require_all" -eq 1 ]; then
  bun run "$dir/live.ts" --root "$root" --require-all
else
  bun run "$dir/live.ts" --root "$root"
fi
