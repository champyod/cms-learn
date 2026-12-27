#!/bin/sh
# Rootless per-service mTLS leaf certificate issuance and renewal loop (ADR 0087).
#
# Runs as uid/gid 10001:10001 with zero capabilities and mounts ONLY the public root_ca.crt
# (never step-ca-data). Each leaf pair is written to a fresh version directory and activated with
# a single atomic symlink swap (mv -Tf), eliminating torn cert/key reads during renewal.
set -eu

CA_URL="${STEP_CA_URL:-https://step-ca:9000}"
CA_ROOT="${STEP_CA_ROOT:-/certs-root/root_ca.crt}"
PROVISIONER="${STEP_CA_PROVISIONER:-cms-services}"
PROVISIONER_PASSWORD_FILE="${PROVISIONER_PASSWORD_FILE:-/run/secrets/step_ca_provisioner_password}"
RENEW_INTERVAL_SECONDS="${ISSUE_RENEW_INTERVAL_SECONDS:-43200}"
CERT_ROOT="${CERT_ROOT:-/certs}"

SERVICES="gateway auth control bank classroom submission judge generator"
INFRA_SERVICES="database nats valkey garage-tls backup stack-init"

wait_for_ca() {
  printf 'step-ca-issuer: waiting for %s\n' "$CA_URL"
  while ! step ca health --ca-url "$CA_URL" --root "$CA_ROOT" >/dev/null 2>&1; do
    sleep 5
  done
}

issue_one() {
  local service="$1" identity="$2" extra_san="${3:-}" dir versions_dir stamp ver_dir prev_target
  dir="${CERT_ROOT}/${service}"
  versions_dir="${dir}/versions"
  stamp="$(date -u +%Y%m%dT%H%M%SZ)-$$"
  ver_dir="${versions_dir}/${stamp}"
  mkdir -p "$ver_dir"

  if [ -n "$extra_san" ]; then
    step ca certificate "$identity" "${ver_dir}/tls.crt" "${ver_dir}/tls.key" \
      --san "$identity" \
      --san "$extra_san" \
      --ca-url "$CA_URL" \
      --root "$CA_ROOT" \
      --provisioner "$PROVISIONER" \
      --provisioner-password-file "$PROVISIONER_PASSWORD_FILE" \
      --not-after 24h \
      --force
  else
    step ca certificate "$identity" "${ver_dir}/tls.crt" "${ver_dir}/tls.key" \
      --ca-url "$CA_URL" \
      --root "$CA_ROOT" \
      --provisioner "$PROVISIONER" \
      --provisioner-password-file "$PROVISIONER_PASSWORD_FILE" \
      --not-after 24h \
      --force
  fi

  cp "$CA_ROOT" "${ver_dir}/ca.crt"
  chmod 0644 "${ver_dir}/tls.crt" "${ver_dir}/ca.crt"
  chmod 0640 "${ver_dir}/tls.key"
  chmod 0755 "$dir" "$versions_dir" "$ver_dir"

  prev_target=""
  if [ -L "${dir}/current" ]; then
    prev_target="$(readlink "${dir}/current" || true)"
  fi

  ln -sfn "versions/${stamp}" "${dir}/current.next"
  mv -Tf "${dir}/current.next" "${dir}/current"

  # Prune old versions, retaining only the active generation and its immediate predecessor.
  for old in "${versions_dir}"/*; do
    [ -d "$old" ] || continue
    rel="versions/$(basename "$old")"
    if [ "$rel" != "versions/${stamp}" ] && [ "$rel" != "$prev_target" ]; then
      rm -rf "$old"
    fi
  done

  printf 'step-ca-issuer: issued %s for %s (24h TTL, atomic symlink swap)\n' "$identity" "$service"
}

wait_for_ca
while true; do
  for service in $SERVICES; do
    # A failed issuance aborts the pass loudly; no cycle silently hides a missing or bad key.
    issue_one "$service" "cms-${service}"
  done
  for service in $INFRA_SERVICES; do
    issue_one "$service" "$service" "127.0.0.1"
  done
  if [ "${ISSUE_ONCE:-0}" = "1" ]; then
    printf 'step-ca-issuer: single pass complete\n'
    exit 0
  fi
  printf 'step-ca-issuer: next renewal in %ss\n' "$RENEW_INTERVAL_SECONDS"
  sleep "$RENEW_INTERVAL_SECONDS"
done
