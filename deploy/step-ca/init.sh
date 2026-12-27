#!/bin/sh
# step-ca bootstrap: generate the CA config and keys into the step-ca-data volume on first start,
# enforce the 24h leaf certificate claims on the cms-services provisioner, and publish only the
# public root_ca.crt to /certs-root so rootless step-ca-issuer never mounts CA private keys.
set -eu

STEPPATH="${STEPPATH:-/home/step}"
CA_CONFIG="${STEPPATH}/config/ca.json"
CA_PASSWORD_FILE="${CA_PASSWORD_FILE:-/run/secrets/step_ca_password}"
PROVISIONER_PASSWORD_FILE="${PROVISIONER_PASSWORD_FILE:-/run/secrets/step_ca_provisioner_password}"
PROVISIONER_NAME="${PROVISIONER_NAME:-cms-services}"
CA_NAME="${CA_NAME:-cms-learn}"
CA_DNS="${CA_DNS:-step-ca}"
ROOT_EXPORT_DIR="${ROOT_EXPORT_DIR:-/certs-root}"

export STEPPATH

if [ ! -f "$CA_CONFIG" ]; then
  step ca init \
    --deployment-type standalone \
    --name "$CA_NAME" \
    --dns "$CA_DNS" \
    --dns 127.0.0.1 \
    --address ":9000" \
    --provisioner "$PROVISIONER_NAME" \
    --password-file "$CA_PASSWORD_FILE" \
    --provisioner-password-file "$PROVISIONER_PASSWORD_FILE"
fi

# Provisioner claims: 24h default and maximum leaf lifetime (ADR 0084). This edits the local
# ca.json directly through --ca-config before the CA starts, so no admin API call is needed.
step ca provisioner update "$PROVISIONER_NAME" \
  --ca-config "$CA_CONFIG" \
  --x509-min-dur 5m \
  --x509-default-dur 24h \
  --x509-max-dur 24h

if [ -d "$ROOT_EXPORT_DIR" ] && [ -r "${STEPPATH}/certs/root_ca.crt" ]; then
  cp "${STEPPATH}/certs/root_ca.crt" "${ROOT_EXPORT_DIR}/root_ca.crt.next"
  chmod 0644 "${ROOT_EXPORT_DIR}/root_ca.crt.next"
  mv -f "${ROOT_EXPORT_DIR}/root_ca.crt.next" "${ROOT_EXPORT_DIR}/root_ca.crt"
fi

exec step-ca "$CA_CONFIG" --password-file "$CA_PASSWORD_FILE"
