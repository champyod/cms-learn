#!/usr/bin/env bash
# Repeatable k6 load/soak benchmarks for the Wave 6 proof bar.
#
# Always runs the static contract (tools/bench/bench/check.ts): the thresholds file and both k6 scripts must
# carry the backend-spec numbers (100 VUs for 30m, read p95 <= 50 ms / p99 <= 120 ms, submit ACK p99 <= 250 ms,
# error rate < 0.1%). With --static-only it exits 0 or 1 and never needs k6.
#
# Live runs need the unmodified k6 CLI (AGPL-3.0 standalone binary or K6_BIN) and a running deployment at
# BASE_URL with TOKEN and TASK_ID. A missing k6 exits 77 (blocked, not passed); a missing BASE_URL/TOKEN/TASK_ID
# exits 2 naming every absent variable; a breached threshold makes k6 exit 99 and this wrapper exits 1.
# --smoke exports VUS=5 DURATION=30s for a fast wiring check; thresholds stay the spec thresholds.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
static_only=0
smoke=0
for arg in "$@"; do
  case "$arg" in
    --static-only) static_only=1 ;;
    --smoke) smoke=1 ;;
    *) echo "bench: unknown argument $arg (usage: run.sh [--static-only] [--smoke])" >&2; exit 2 ;;
  esac
done

bun run "$dir/check.ts" --root "$root" || exit 1
if [ "$static_only" -eq 1 ]; then
  echo "bench static contract: OK"
  exit 0
fi

k6_bin="${K6_BIN:-}"
if [ -z "$k6_bin" ]; then
  k6_bin="$(command -v k6 2>/dev/null || true)"
fi
if [ -z "$k6_bin" ] || [ ! -x "$k6_bin" ]; then
  echo "bench blocked: the k6 CLI is not installed (install the pinned k6 binary or set K6_BIN); no benchmark ran and nothing passed"
  exit 77
fi

pins_file="$root/tools/bench/supply-chain/pins.json"
expected_k6="$(bun -e 'const p = JSON.parse(await Bun.file(process.argv[1]).text()); const a = p.artifacts.find((entry) => entry.name === "k6"); console.log(a ? a.version : "");' "$pins_file" 2>/dev/null || true)"
[ -n "$expected_k6" ] || { echo "bench REFUSED: pins.json has no k6 pin to check the k6 CLI against" >&2; exit 2; }
reported_k6="$("$k6_bin" version 2>&1 | sed -n 's/.*k6 v\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' | head -1)"
if [ "$reported_k6" != "$expected_k6" ]; then
  echo "bench REFUSED: k6 at $k6_bin reports ${reported_k6:-unknown}; pins.json requires ${expected_k6}" >&2
  exit 2
fi

missing=()
[ -n "${BASE_URL:-}" ] || missing+=("BASE_URL (the deployment origin the benchmark drives)")
[ -n "${TOKEN:-}" ] || missing+=("TOKEN (a PAT for the benchmark principal)")
[ -n "${TASK_ID:-}" ] || missing+=("TASK_ID (a published task the read and submit scenarios use)")
if [ "${#missing[@]}" -gt 0 ]; then
  printf 'bench REFUSED: the live benchmark needs:\n' >&2
  for item in "${missing[@]}"; do printf '  - %s\n' "$item" >&2; done
  exit 2
fi

run_id="$(date -u +%Y%m%dT%H%M%SZ)-$$"
out="${BENCH_OUT:-$root/build/bench}/$run_id"
mkdir -p "$out"
if [ "$smoke" -eq 1 ]; then
  export VUS="${VUS:-5}"
  export DURATION="${DURATION:-30s}"
fi

status=0
for script in bench-read.js bench-submit.js; do
  summary="$out/${script%.js}-summary.json"
  echo "bench: running $script at ${VUS:-100} VUs for ${DURATION:-30m} (results in ${out})"
  rc=0
  "$k6_bin" run --summary-export="$summary" "$dir/$script" || rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "bench FAILED: $script exited $rc (k6 exits 99 when a threshold is breached)" >&2
    status=1
    break
  fi
  echo "bench: $script passed its thresholds; summary at ${summary##*/}"
done
[ "$status" -eq 0 ] && echo "bench: OK"
exit "$status"
