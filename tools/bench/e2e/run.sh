#!/usr/bin/env bash
# The live end-to-end harness: 6 logical databases, step-ca mTLS, NATS JetStream, Valkey, Garage S3.
#
# Every piece is a real driver:
#   - contract: tools/bench/e2e/contract.ts asserts the deployment/static contract from committed files.
#   - postgres: pg-live.sh boots a scratch server (initdb/psql or an ephemeral --network none container),
#     applies deploy/postgres/roles.sql and all six services' migrations, tests rollback and concurrent
#     migration, and attempts the least-privilege contract with every runtime role.
#   - mtls:     mtls-live.sh creates an ephemeral test CA and proves 24h per-service identities and a real
#     mTLS handshake between two service identities, refusing a certificate from another CA.
#   - valkey:   valkey-live.sh runs an ephemeral Valkey container from the compose-pinned image with the
#     deployment's valkey.conf (test PKI + scratch ACL) and checks ACL AUTH, maxmemory-policy and every
#     namespace TTL over RESP with a client certificate.
#   - nats:     nats-live.sh runs an ephemeral NATS JetStream container with the deployment's nats.conf
#     (test PKI) and creates all 7 streams from deploy/nats/streams.json through the JetStream API over
#     TLS with a client certificate, publishing a header-carrying message to each.
#   - garage:   garage-live.sh runs an ephemeral Garage container from the compose-pinned image with the
#     deployment's garage.toml and performs a SigV4 PUT/GET SHA-256 round-trip on a scratch bucket.
#
# Drivers use ephemeral containers on unique names, bind loopback ports only and remove everything on
# exit; no production container, network, volume, key or endpoint is touched. A driver whose prerequisite
# is absent prints `BLOCKED  <piece> - <prerequisite>` and that piece is NOT counted as passed.
#
# Exit: 0 every piece ran and passed; 1 a check failed or (with --require-all) any piece was BLOCKED;
# 77 the runnable pieces passed but at least one piece was BLOCKED (never a pass; CI must not treat it as one).
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
static_only=0
require_all=0
for arg in "$@"; do
  case "$arg" in
    --static-only) static_only=1 ;;
    --require-all) require_all=1 ;;
    *) echo "e2e: unknown argument $arg (usage: run.sh [--static-only] [--require-all])" >&2; exit 2 ;;
  esac
done

bun run "$dir/contract.ts" --root "$root" || exit 1
if [ "$static_only" -eq 1 ]; then
  echo "e2e contract: OK"
  exit 0
fi

passed=0
failed=0
blocked_items=()

run_piece() {  # label, script
  local label="$1" script="$2" status
  bash "$dir/$script"
  status=$?
  if [ "$status" -eq 0 ]; then
    passed=$((passed + 1))
  elif [ "$status" -eq 77 ]; then
    blocked_items+=("$label")
  else
    failed=$((failed + 1))
  fi
}

run_piece "PostgreSQL 6-database" "pg-live.sh"
run_piece "mTLS handshake" "mtls-live.sh"
run_piece "Valkey" "valkey-live.sh"
run_piece "NATS JetStream" "nats-live.sh"
run_piece "Garage S3" "garage-live.sh"

blocked="${#blocked_items[@]}"
printf '\ne2e summary: %s piece(s) passed, %s BLOCKED (not pass), %s failed\n' "$passed" "$blocked" "$failed"
if [ "$failed" -gt 0 ]; then
  exit 1
fi
if [ "$blocked" -gt 0 ]; then
  if [ "$require_all" -eq 1 ]; then
    printf 'e2e FAILED: --require-all is set and %s piece(s) are BLOCKED:\n' "$blocked" >&2
    for item in "${blocked_items[@]}"; do printf '  - %s\n' "$item" >&2; done
    exit 1
  fi
  printf 'e2e BLOCKED (not pass): %s piece(s) did not run; see the BLOCKED lines above for the exact prerequisite\n' "$blocked"
  exit 77
fi
echo "e2e: OK"
