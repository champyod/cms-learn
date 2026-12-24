#!/bin/sh
# Per-service mTLS leaf certificate issuance and renewal loop.
#
# Each of the eight services gets its own certificate volume at /certs/<service>, with its own
# identity (cms-<service>) issued by the cms-services JWK provisioner at 24h. Certificates are
# renewed every 12h (half the 24h TTL) and replaced atomically; services reload them through
# grpc++ FileWatcherCertificateProvider from their read-only mount.
set -eu

CA_URL="${STEP_CA_URL:-https://step-ca:9000}"
CA_ROOT="${STEP_CA_ROOT:-/home/step/certs/root_ca.crt}"
PROVISIONER="${STEP_CA_PROVISIONER:-cms-services}"
PROVISIONER_PASSWORD_FILE="${PROVISIONER_PASSWORD_FILE:-/run/secrets/step_ca_provisioner_password}"
RENEW_INTERVAL_SECONDS="${ISSUE_RENEW_INTERVAL_SECONDS:-43200}"
SERVICE_UID="${SERVICE_UID:-10001}"
SERVICE_GID="${SERVICE_GID:-10001}"
CERT_ROOT="${CERT_ROOT:-/certs}"

SERVICES="gateway auth control bank classroom submission judge generator"

wait_for_ca() {
  printf 'step-ca-issuer: waiting for %s\n' "$CA_URL"
  while ! step ca health --ca-url "$CA_URL" --root "$CA_ROOT" >/dev/null 2>&1; do
    sleep 5
  done
}

issue_one() {
  local service="$1" dir="${CERT_ROOT}/$1" identity="cms-$1" tmp
  mkdir -p "$dir"
  tmp="${dir}/new"
  rm -f "$tmp"
  mkdir -p "$tmp"
  step ca certificate "$identity" "${tmp}/tls.crt" "${tmp}/tls.key" \
    --ca-url "$CA_URL" \
    --root "$CA_ROOT" \
    --provisioner "$PROVISIONER" \
    --provisioner-password-file "$PROVISIONER_PASSWORD_FILE" \
    --not-after 24h \
    --force
  cp "$CA_ROOT" "${tmp}/ca.crt"
  chmod 0644 "${tmp}/tls.crt" "${tmp}/ca.crt"
  chmod 0600 "${tmp}/tls.key"
  chown -R "${SERVICE_UID}:${SERVICE_GID}" "$dir"
  mv "${tmp}/tls.crt" "${dir}/tls.crt"
  mv "${tmp}/tls.key" "${dir}/tls.key"
  mv "${tmp}/ca.crt" "${dir}/ca.crt"
  rmdir "$tmp"
  printf 'step-ca-issuer: issued %s for %s (24h TTL)\n' "$identity" "$service"
}

wait_for_ca
while true; do
  for service in $SERVICES; do
    # A failed issuance aborts the pass loudly; no cycle silently hides a missing or root-owned key.
    issue_one "$service"
  done
  if [ "${ISSUE_ONCE:-0}" = "1" ]; then
    printf 'step-ca-issuer: single pass complete\n'
    exit 0
  fi
  printf 'step-ca-issuer: next renewal in %ss\n' "$RENEW_INTERVAL_SECONDS"
  sleep "$RENEW_INTERVAL_SECONDS"
done
