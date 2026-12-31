#!/usr/bin/env bash
# Continuous offsite WAL-G mirror (ADR 0090).
#
# PostgreSQL archives PGP-encrypted WAL segments to the local WAL spool volume (zero egress,
# immune to Garage/ISP blips). This script mirrors new segments from that spool to the distinct
# offsite append-only S3 bucket every 1-5 minutes so RPO stays <= 5 minutes.
set -euo pipefail

WAL_SPOOL_DIR="${WAL_SPOOL_DIR:-/var/lib/wal-spool/wal-g}"
: "${WALG_OFFSITE_S3_PREFIX:?WALG_OFFSITE_S3_PREFIX is required (offsite append-only S3 target)}"
OFFSITE_S3_ENDPOINT="${OFFSITE_S3_ENDPOINT:-}"
OFFSITE_S3_REGION="${OFFSITE_S3_REGION:-us-east-1}"
OFFSITE_ACCESS_KEY_FILE="${OFFSITE_ACCESS_KEY_FILE:-/run/secrets/offsite_s3_access_key_id}"
OFFSITE_SECRET_KEY_FILE="${OFFSITE_SECRET_KEY_FILE:-/run/secrets/offsite_s3_secret_access_key}"

case "$WALG_OFFSITE_S3_PREFIX" in
  *garage:3900*|*garage-tls:3900*)
    echo "wal-mirror: refusing: WALG_OFFSITE_S3_PREFIX must be distinct from the local Garage cluster" >&2
    exit 1
    ;;
esac
if [ -n "$OFFSITE_S3_ENDPOINT" ]; then
  case "$OFFSITE_S3_ENDPOINT" in
    *garage:3900*|*garage-tls:3900*)
      echo "wal-mirror: refusing: OFFSITE_S3_ENDPOINT must be distinct from the local Garage cluster" >&2
      exit 1
      ;;
  esac
fi
if compgen -G "/run/secrets/*private*" >/dev/null 2>&1; then
  echo "wal-mirror: refusing: private key material is mounted on the production host" >&2
  exit 1
fi

[ -d "$WAL_SPOOL_DIR" ] || { echo "wal-mirror: missing WAL spool directory ${WAL_SPOOL_DIR}" >&2; exit 1; }
[ -r "$OFFSITE_ACCESS_KEY_FILE" ] || { echo "wal-mirror: offsite S3 access key file is not readable" >&2; exit 1; }
[ -r "$OFFSITE_SECRET_KEY_FILE" ] || { echo "wal-mirror: offsite S3 secret key file is not readable" >&2; exit 1; }

endpoint_args=()
if [ -n "$OFFSITE_S3_ENDPOINT" ]; then
  endpoint_args=(--endpoint-url "$OFFSITE_S3_ENDPOINT")
fi

# Never use local Garage credentials or endpoint when mirroring offsite; append-only keys only.
env -u AWS_ENDPOINT -u AWS_ENDPOINT_URL -u AWS_SESSION_TOKEN \
  AWS_ACCESS_KEY_ID="$(cat "$OFFSITE_ACCESS_KEY_FILE")" \
  AWS_SECRET_ACCESS_KEY="$(cat "$OFFSITE_SECRET_KEY_FILE")" \
  AWS_DEFAULT_REGION="$OFFSITE_S3_REGION" \
  aws "${endpoint_args[@]}" s3 sync --no-progress "$WAL_SPOOL_DIR" "$WALG_OFFSITE_S3_PREFIX"
