#!/usr/bin/env bash
# Live end-to-end proof for a booted cms-learn Docker Compose stack.
#
# Stages (default: all in order):
#   provision  pki-init/stack-init one-shots, Garage buckets and least-privilege keys, CrowdSec
#              bouncer, and the NATS JetStream streams verified over mTLS
#   seed       proof learner principal (Argon2id), published bank task with translations and a
#              Garage archive uploaded over Garage TLS, and gateway/bank read-through checks
#   proof      login via the edge, submit cpp20/python3_cpython/java_lts/rust through the gateway API,
#              capture the SSE verdict stream, check submission DB rows over TLS, judge-broker and
#              judge-runner logs, and NATS jobs/events over mTLS
#   observe    9 application containers (8 services) healthy, support services, selected
#              observability profile, pki-init/stack-init/obs-guard one-shots and obs-guard matrix
#
# Usage: run.sh [provision|seed|proof|observe ...] [--profile obs-lean|obs-apm]
# Env: CMS_PROOF_COMPOSE_EXTRA colon-separated compose overrides (for example a host port bind),
#      CMS_PROOF_INSECURE=1 for the Caddy local CA on localhost, CMS_PROOF_BASE_URL to override.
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
