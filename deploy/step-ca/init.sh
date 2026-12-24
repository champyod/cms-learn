#!/bin/sh
# step-ca bootstrap: generate the CA config and keys into the step-ca-data volume on first start,
# then enforce the 24h leaf certificate claims on the cms-services provisioner. No config or key
# material is tracked; the tracked contract is deploy/step-ca/claims.json.
set -eu

STEPPATH="${STEPPATH:-/home/step}"
CA_CONFIG="${STEPPATH}/config/ca.json"
CA_PASSWORD_FILE="${CA_PASSWORD_FILE:-/run/secrets/step_ca_password}"
PROVISIONER_PASSWORD_FILE="${PROVISIONER_PASSWORD_FILE:-/run/secrets/step_ca_provisioner_password}"
PROVISIONER_NAME="${PROVISIONER_NAME:-cms-services}"
CA_NAME="${CA_NAME:-cms-learn}"
CA_DNS="${CA_DNS:-step-ca}"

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

exec step-ca "$CA_CONFIG" --password-file "$CA_PASSWORD_FILE"
