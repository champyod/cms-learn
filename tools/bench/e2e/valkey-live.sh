#!/usr/bin/env bash
# Live Valkey TLS proof: boots an ephemeral Valkey container from the compose-pinned image with the
# deployment's valkey.conf copied with its TLS paths and ACL file rewritten to an ephemeral test PKI
# and mounted ACL, then verifies ACL authentication, maxmemory-policy allkeys-lfu and every cache
# namespace TTL from the e2e manifest over a real TLS RESP connection with a client certificate.
# Publishes on 127.0.0.1 only, unique container name, removed on exit; no production container,
# network, volume or key is touched.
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
command -v openssl >/dev/null 2>&1 || e2e_blocked "Valkey live" "openssl CLI to create the ephemeral test CA, server and client certificates"

name="cms-e2e-valkey-$$-$RANDOM"
work="$(mktemp -d)"
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT
chmod 755 "$work"
e2e_make_test_pki "$work" || { echo "valkey FAILED: could not create the ephemeral test PKI with openssl" >&2; exit 1; }

password="$(head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n')"
printf 'user default on >%s ~* &* +@all\n' "$password" > "$work/valkey_acl"
sed -e 's|/var/lib/cms-learn/tls/current|/etc/cms-e2e/tls|g' \
  -e 's|aclfile /run/secrets/valkey_acl|aclfile /etc/cms-e2e/valkey_acl|' \
  "$root/deploy/valkey/valkey.conf" > "$work/valkey.conf"
chmod 644 "$work/valkey.conf" "$work/valkey_acl"
docker run -d --rm --name "$name" --label cms.e2e=1 \
  -p 127.0.0.1::6379 \
  -v "$work/valkey.conf:/etc/cms-e2e/valkey.conf:ro" \
  -v "$work/tls:/etc/cms-e2e/tls:ro" \
  -v "$work/valkey_acl:/etc/cms-e2e/valkey_acl:ro" \
  "$image" valkey-server /etc/cms-e2e/valkey.conf >/dev/null || { echo "valkey FAILED: container did not start" >&2; exit 1; }
port="$(e2e_published_port "$name" 6379)"
[ -n "$port" ] || { echo "valkey FAILED: no published loopback port" >&2; exit 1; }
bun run "$dir/valkey-driver.ts" --root "$root" --port "$port" --password "$password" \
  --tls-cert "$work/tls/client.crt" --tls-key "$work/tls/client.key" --tls-ca "$work/tls/ca.crt"
status=$?
if [ "$status" -eq 0 ]; then echo "valkey live: OK"; fi
exit "$status"
