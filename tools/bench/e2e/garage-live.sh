#!/usr/bin/env bash
# Live Garage S3 proof: boots an ephemeral Garage container from the compose-pinned image with the
# deployment's garage.toml (only runtime addresses/paths substituted), creates the single-node layout,
# the cms-learn bucket and a scratch key, then performs a SigV4 PUT/GET SHA-256 round-trip through the
# S3 API and checks an unsigned GET is refused. Publishes on 127.0.0.1 only, unique container name,
# removed on exit; no production container, network, volume or key is touched.
# Exit: 0 proved, 1 failed, 77 BLOCKED.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
# shellcheck source=tools/bench/e2e/lib.sh
. "$dir/lib.sh"

if ! e2e_have_docker; then
  e2e_blocked "Garage S3 live" "docker daemon to run an ephemeral dxflrs/garage container (Garage endpoint/keys absent path)"
fi
image="$(e2e_compose_image "$root" garage)" || e2e_blocked "Garage S3 live" "compose service garage has no pinned image"
e2e_image_ready "$image" || e2e_blocked "Garage S3 live" "docker image ${image} is not present locally (set CMS_E2E_ALLOW_PULL=1 to pull it)"
command -v bun >/dev/null 2>&1 || e2e_blocked "Garage S3 live" "bun runtime for the SigV4 driver"

name="cms-e2e-garage-$$-$RANDOM"
work="$(mktemp -d)"
mkdir -p "$work/meta" "$work/data" "$work/secrets"
chmod 777 "$work" "$work/meta" "$work/data"
head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$work/secrets/rpc"
head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$work/secrets/admin"
chmod 600 "$work/secrets/rpc" "$work/secrets/admin"
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

sed -E 's|^rpc_public_addr = .*|rpc_public_addr = "127.0.0.1:3901"|' "$root/deploy/garage/garage.toml" > "$work/garage.toml"
rpc_path="$(sed -n 's/^rpc_secret_file = "\(.*\)"/\1/p' "$work/garage.toml" | head -1)"
admin_path="$(sed -n 's/^admin_token_file = "\(.*\)"/\1/p' "$work/garage.toml" | head -1)"
[ -n "$rpc_path" ] && [ -n "$admin_path" ] || { echo "garage FAILED: deploy/garage/garage.toml names no rpc_secret_file/admin_token_file" >&2; exit 1; }
docker run -d --rm --name "$name" --label cms.e2e=1 --user "$(id -u):$(id -g)" \
  -p 127.0.0.1::3900 \
  -v "$work/garage.toml:/etc/garage/garage.toml:ro" \
  -v "$work/meta:/var/lib/garage/meta" \
  -v "$work/data:/var/lib/garage/data" \
  -v "$work/secrets/rpc:${rpc_path}:ro" \
  -v "$work/secrets/admin:${admin_path}:ro" \
  "$image" /garage -c /etc/garage/garage.toml server >/dev/null || { echo "garage FAILED: container did not start" >&2; exit 1; }

garage() { docker exec --user "$(id -u):$(id -g)" "$name" /garage -c /etc/garage/garage.toml "$@"; }
ready=0
for _ in $(seq 1 40); do
  if garage status >/dev/null 2>&1; then ready=1; break; fi
  if ! docker ps --filter "name=$name" --format '{{.Names}}' | grep -q "$name"; then break; fi
  sleep 0.5
done
if [ "$ready" -eq 0 ]; then
  echo "garage FAILED: the server did not become ready with deploy/garage/garage.toml:" >&2
  docker logs "$name" 2>&1 | tail -5 >&2
  exit 1
fi

node="$(garage node id 2>/dev/null | tr -d '\r' | grep -E '^[0-9a-f]{64}@' | cut -d@ -f1 | head -1)"
[ -n "$node" ] || { echo "garage FAILED: could not read the node id" >&2; exit 1; }
garage layout assign -z dc1 -c 1G "$node" >/dev/null 2>&1 || { echo "garage FAILED: layout assign failed" >&2; exit 1; }
garage layout apply --version 1 >/dev/null 2>&1 || { echo "garage FAILED: layout apply failed" >&2; exit 1; }
garage bucket create cms-learn >/dev/null 2>&1 || { echo "garage FAILED: bucket create failed" >&2; exit 1; }
garage key create cms-e2e-key >/dev/null 2>&1 || { echo "garage FAILED: key create failed" >&2; exit 1; }
key_info="$(garage key info cms-e2e-key --show-secret 2>/dev/null | tr -d '\r')"
access_key="$(printf '%s\n' "$key_info" | sed -n 's/^Key ID: *//p' | head -1)"
secret_key="$(printf '%s\n' "$key_info" | sed -n 's/^Secret key: *//p' | head -1)"
[ -n "$access_key" ] && [ -n "$secret_key" ] || { echo "garage FAILED: could not read the scratch key credentials" >&2; exit 1; }
garage bucket allow --read --write --owner cms-learn --key cms-e2e-key >/dev/null 2>&1 || { echo "garage FAILED: bucket allow failed" >&2; exit 1; }
port="$(e2e_published_port "$name" 3900)"
[ -n "$port" ] || { echo "garage FAILED: no published loopback port" >&2; exit 1; }
bun run "$dir/garage-driver.ts" --root "$root" --port "$port" --access-key "$access_key" --secret-key "$secret_key"
status=$?
if [ "$status" -eq 0 ]; then echo "garage live: OK"; fi
exit "$status"
