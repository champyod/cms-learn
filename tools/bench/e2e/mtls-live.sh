#!/usr/bin/env bash
# Live mTLS proof: an ephemeral test CA issues one 24h leaf certificate per gRPC service identity,
# a TLS server presents the auth identity, a banking peer verifies it with its own client identity,
# and a certificate signed by another CA is refused. No production PKI, key or endpoint is touched.
# Exit: 0 proved, 1 failed, 77 BLOCKED (prerequisite printed).
set -uo pipefail

dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$dir/../../.." && pwd)"
# shellcheck source=tools/bench/e2e/lib.sh
. "$dir/lib.sh"

services=(gateway auth control bank classroom submission judge generator)
if ! command -v openssl >/dev/null 2>&1; then
  e2e_blocked "mTLS live handshake" "openssl CLI (1.1.1+) to create the ephemeral test CA and run the handshake"
fi

work="$(mktemp -d)"
server_pid=""
cleanup() {
  [ -n "$server_pid" ] && kill "$server_pid" >/dev/null 2>&1 || true
  exec 9>&- 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

openssl ecparam -name prime256v1 -genkey -noout -out "$work/ca.key" 2>/dev/null
openssl req -x509 -new -key "$work/ca.key" -days 1 -subj "/CN=cms-e2e-test-ca" \
  -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
  -out "$work/ca.crt" 2>/dev/null || { echo "mtls FAILED: could not create the test CA" >&2; exit 1; }

openssl ecparam -name prime256v1 -genkey -noout -out "$work/rogue-ca.key" 2>/dev/null
openssl req -x509 -new -key "$work/rogue-ca.key" -days 1 -subj "/CN=cms-e2e-rogue-ca" \
  -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
  -out "$work/rogue-ca.crt" 2>/dev/null

fail() { echo "mtls FAILED: $1" >&2; exit 1; }
for svc in "${services[@]}"; do
  openssl ecparam -name prime256v1 -genkey -noout -out "$work/$svc.key" 2>/dev/null
  openssl req -new -key "$work/$svc.key" -subj "/CN=cms-$svc" -out "$work/$svc.csr" 2>/dev/null
  openssl x509 -req -in "$work/$svc.csr" -CA "$work/ca.crt" -CAkey "$work/ca.key" -CAcreateserial \
    -days 1 -extfile <(printf 'subjectAltName=DNS:%s,DNS:%s.internal\nextendedKeyUsage=serverAuth,clientAuth\n' "$svc" "$svc") \
    -out "$work/$svc.crt" 2>/dev/null || fail "leaf certificate for $svc was not issued"
done
openssl ecparam -name prime256v1 -genkey -noout -out "$work/rogue-client.key" 2>/dev/null
openssl req -new -key "$work/rogue-client.key" -subj "/CN=cms-rogue" -out "$work/rogue-client.csr" 2>/dev/null
openssl x509 -req -in "$work/rogue-client.csr" -CA "$work/rogue-ca.crt" -CAkey "$work/rogue-ca.key" \
  -days 1 -out "$work/rogue-client.crt" 2>/dev/null

seen_keys=" "
for svc in "${services[@]}"; do
  # Every service holds its own key and its certificate names that service identity.
  fingerprint="$(openssl x509 -in "$work/$svc.crt" -noout -fingerprint -sha256 | cut -d= -f2)"
  case "$seen_keys" in *" $fingerprint "*) fail "two services share the certificate identity $fingerprint" ;; esac
  seen_keys="$seen_keys$fingerprint "
  openssl x509 -in "$work/$svc.crt" -noout -ext subjectAltName 2>/dev/null | grep -q "DNS:$svc" \
    || fail "certificate for $svc lacks SAN DNS:$svc"
  not_before="$(openssl x509 -in "$work/$svc.crt" -noout -startdate | cut -d= -f2)"
  not_after="$(openssl x509 -in "$work/$svc.crt" -noout -enddate | cut -d= -f2)"
  ttl="$(( $(date -u -d "$not_after" +%s) - $(date -u -d "$not_before" +%s) ))"
  [ "$ttl" -eq 86400 ] || fail "certificate for $svc lasts ${ttl}s, expected 86400s (24h)"
done
echo "  [ok]   test CA issued ${#services[@]} distinct 24h service identities with per-service SANs"

port=$(( (RANDOM % 10000) + 42000 ))
# s_server exits when its stdin reaches EOF, so hold a FIFO open for the lifetime of the test.
mkfifo "$work/server.in"
exec 9<>"$work/server.in"
openssl s_server -accept "127.0.0.1:${port}" -cert "$work/auth.crt" -key "$work/auth.key" \
  -CAfile "$work/ca.crt" -Verify 1 -verify_return_error \
  <"$work/server.in" >"$work/server.log" 2>&1 &
server_pid=$!
e2e_wait_tcp 127.0.0.1 "$port" 30 || fail "the test TLS server did not listen"

printf 'GET / HTTP/1.0\r\n\r\n' | timeout 15 openssl s_client -connect "127.0.0.1:${port}" \
  -cert "$work/bank.crt" -key "$work/bank.key" -CAfile "$work/ca.crt" -verify_return_error -verify_hostname auth \
  >"$work/client.log" 2>&1 || fail "mTLS handshake between bank and auth was refused: $(tail -2 "$work/client.log" | tr '\n' ' ')"
grep -q "Verify return code: 0 (ok)" "$work/client.log" || fail "client did not verify the auth server certificate"
grep -Eq "CN ?= ?cms-auth" "$work/client.log" || fail "client saw a different server identity than CN=cms-auth"
echo "  [ok]   bank client verified the auth server certificate chain through the CA (CN=cms-auth, verified OK)"

printf 'GET / HTTP/1.0\r\n\r\n' | timeout 15 openssl s_client -connect "127.0.0.1:${port}" \
  -cert "$work/rogue-client.crt" -key "$work/rogue-client.key" -CAfile "$work/ca.crt" \
  >"$work/rogue.log" 2>&1 || true
rejected=0
for _ in $(seq 1 20); do
  if grep -q "CN = cms-rogue\|CN=cms-rogue" "$work/server.log" && grep -q "certificate verify failed\|verify error:num=20" "$work/server.log"; then
    rejected=1
    break
  fi
  sleep 0.1
done
[ "$rejected" -eq 1 ] || fail "a client certificate from a different CA was not rejected by the server"
echo "  [ok]   a certificate from a different CA was refused by the server (certificate verify failed)"
echo "mtls live: OK"
