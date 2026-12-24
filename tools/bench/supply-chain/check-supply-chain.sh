#!/usr/bin/env bash
# Static supply-chain gate: pins, SBOM drift, Trivy configuration and wrapper contract.
# Runnable without Trivy or docker; the live scan is tools/bench/supply-chain/trivy-scan.sh.
set -uo pipefail
dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
while [ "$#" -gt 0 ]; do
  case "$1" in
    --root) root="${2:?--root needs a directory}"; shift 2 ;;
    *) echo "supply-chain: unknown argument $1" >&2; exit 2 ;;
  esac
done
if ! bun run "$dir/check.ts" --root "$root"; then
  exit 1
fi
echo "supply-chain static contract: OK"
