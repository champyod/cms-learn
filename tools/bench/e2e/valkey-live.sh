#!/usr/bin/env bash
# Live Valkey proof: boots an ephemeral Valkey container from the compose-pinned image with the
# deployment's valkey.conf mounted, then verifies maxmemory-policy allkeys-lfu and every cache
# namespace TTL from the e2e manifest over a real RESP connection. Publishes on 127.0.0.1 only,
# unique container name, removed on exit; no production container or network is touched.
# Exit: 0 proved, 1 failed, 77 BLOCKED.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
# shellcheck source=tools/bench/e2e/lib.sh
. "$dir/lib.sh"

if ! e2e_have_docker; then
  e2e_blocked "Valkey live" "docker daemon to run an ephemeral valkey/valkey container (valkey-server/valkey-cli absent path)"
fi
image="$(e2e_compose_image "$root" valkey)" || e2e_blocked "Valkey live" "compose service valkey has no pinned image"
e2e_image_ready "$image" || e2e_blocked "Valkey live" "docker image ${image} is not present locally (set CMS_E2E_ALLOW_PULL=1 to pull it)"
command -v bun >/dev/null 2>&1 || e2e_blocked "Valkey live" "bun runtime for the RESP driver"

name="cms-e2e-valkey-$$-$RANDOM"
work="$(mktemp -d)"
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

cp "$root/deploy/valkey/valkey.conf" "$work/valkey.conf"
printf '\nprotected-mode no\n' >> "$work/valkey.conf"
# The deployment config references an ACL file; the ephemeral test provides a throwaway one.
printf 'user default on nopass ~* &* +@all\n' > "$work/valkey_acl"
chmod 644 "$work/valkey_acl"
docker run -d --rm --name "$name" --label cms.e2e=1 \
  -p 127.0.0.1::6379 \
  -v "$work/valkey.conf:/etc/valkey-e2e.conf:ro" \
  -v "$work/valkey_acl:/run/secrets/valkey_acl:ro" \
  "$image" valkey-server /etc/valkey-e2e.conf >/dev/null || { echo "valkey FAILED: container did not start" >&2; exit 1; }
port="$(e2e_published_port "$name" 6379)"
[ -n "$port" ] || { echo "valkey FAILED: no published loopback port" >&2; exit 1; }
bun run "$dir/valkey-driver.ts" --root "$root" --port "$port"
status=$?
if [ "$status" -eq 0 ]; then echo "valkey live: OK"; fi
exit "$status"
