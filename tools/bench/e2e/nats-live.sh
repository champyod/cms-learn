#!/usr/bin/env bash
# Live NATS JetStream proof: boots an ephemeral NATS server from the compose-pinned image with the
# deployment's nats.conf mounted, creates all 7 streams from deploy/nats/streams.json through the
# JetStream API, verifies retention/discard/rollup settings, and publishes one header-carrying message
# per stream and reads its publish ack. Publishes on 127.0.0.1 only, unique container name, removed on
# exit; no production container or network is touched.
# Exit: 0 proved, 1 failed, 77 BLOCKED.
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
# shellcheck source=tools/bench/e2e/lib.sh
. "$dir/lib.sh"

if ! e2e_have_docker; then
  e2e_blocked "NATS JetStream live" "docker daemon to run an ephemeral nats container (nats-server/nats CLI absent path)"
fi
image="$(e2e_compose_image "$root" nats)" || e2e_blocked "NATS JetStream live" "compose service nats has no pinned image"
e2e_image_ready "$image" || e2e_blocked "NATS JetStream live" "docker image ${image} is not present locally (set CMS_E2E_ALLOW_PULL=1 to pull it)"
command -v bun >/dev/null 2>&1 || e2e_blocked "NATS JetStream live" "bun runtime for the JetStream protocol driver"

name="cms-e2e-nats-$$-$RANDOM"
work="$(mktemp -d)"
mkdir -p "$work/data"
chmod 777 "$work/data"
password="$(head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n')"
cat > "$work/nats_auth_conf" <<CONF
authorization {
  users = [
    { user: "e2e", password: "$password" }
  ]
}
CONF
chmod 644 "$work/nats_auth_conf"
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

docker run -d --rm --name "$name" --label cms.e2e=1 --user "$(id -u):$(id -g)" \
  -p 127.0.0.1::4222 \
  -v "$root/deploy/nats/nats.conf:/etc/nats/nats.conf:ro" \
  -v "$work/nats_auth_conf:/run/secrets/nats_auth_conf:ro" \
  -v "$work/data:/data" \
  "$image" -c /etc/nats/nats.conf >/dev/null || { echo "nats FAILED: container did not start" >&2; exit 1; }
port="$(e2e_published_port "$name" 4222)"
[ -n "$port" ] || { echo "nats FAILED: no published loopback port: $(docker logs "$name" 2>&1 | tail -2 | tr '\n' ' ')" >&2; exit 1; }
bun run "$dir/nats-driver.ts" --root "$root" --port "$port" --user e2e --pass "$password"
status=$?
if [ "$status" -eq 0 ]; then echo "nats live: OK"; fi
exit "$status"
