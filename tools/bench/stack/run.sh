#!/usr/bin/env bash
# Live end-to-end proof for a booted cms-learn Docker Compose stack.
#
# Stages (default: all in order):
#   provision  Garage layout, buckets cms-learn + submissions, key read/write, CrowdSec bouncer,
#              and the 7 NATS JetStream streams from deploy/nats/streams.json
#   seed       proof learner principal (Argon2id), published bank task with a Garage archive, and
#              gateway/bank read-through checks
#   proof      login, submit cpp20/python3_cpython/java_lts/rust through the gateway API, capture the
#              SSE verdict stream, check submission DB rows, NATS jobs/events and judge nsjail evidence
#   observe    8 healthy services, selected observability profile booted, obs-guard matrix
#
# Usage: run.sh [provision|seed|proof|observe ...] [--profile obs-lean|obs-apm]
# Exit: 0 pass, 1 an assertion failed, 2 missing prerequisite or usage.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
stages=()
profile=()
while [ "$#" -gt 0 ]; do
  case "$1" in
    provision|seed|proof|observe) stages+=("$1"); shift ;;
    --profile)
      [ "$#" -ge 2 ] || { echo "stack: --profile needs obs-lean or obs-apm" >&2; exit 2; }
      profile=(--profile "$2"); shift 2 ;;
    --profile=*)
      profile=(--profile "${1#--profile=}"); shift ;;
    -h|--help)
      awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "stack: unknown argument $1 (usage: run.sh [provision|seed|proof|observe ...] [--profile obs-lean|obs-apm])" >&2; exit 2 ;;
  esac
done
if [ "${#stages[@]}" -eq 0 ]; then
  stages=(provision seed proof observe)
fi
command -v bun >/dev/null 2>&1 || { echo "stack BLOCKED: bun is not installed or not on PATH" >&2; exit 2; }

for stage in "${stages[@]}"; do
  echo "stack: $stage"
  args=()
  if [ "$stage" = "observe" ] && [ "${#profile[@]}" -gt 0 ]; then
    args=("${profile[@]}")
  fi
  bun run "$dir/$stage.ts" "${args[@]}"
  status=$?
  if [ "$status" -ne 0 ]; then
    echo "stack: stage $stage exited $status" >&2
    exit "$status"
  fi
done
echo "stack: OK"
