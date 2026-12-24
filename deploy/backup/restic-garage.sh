#!/usr/bin/env bash
# Encrypted restic snapshot of Garage S3 data AND metadata to a distinct offsite repository.
#
# Credential boundary (ADR 0085): production holds only append-only offsite upload credentials
# (separate secret files, never the Garage S3 keys), and the offsite key has no delete rights.
# Retention/prune runs only in restic-prune.sh on the isolated offline host with admin credentials.
set -euo pipefail

: "${RESTIC_REPOSITORY:?RESTIC_REPOSITORY is required}"
: "${RESTIC_PASSWORD_FILE:?RESTIC_PASSWORD_FILE is required}"
GARAGE_DATA_DIR="${GARAGE_DATA_DIR:-/var/lib/garage/data}"
GARAGE_META_DIR="${GARAGE_META_DIR:-/var/lib/garage/meta}"
GARAGE_SNAPSHOTS_DIR="${GARAGE_SNAPSHOTS_DIR:-/var/lib/garage/snapshots}"
GARAGE_S3_ENDPOINT="${GARAGE_S3_ENDPOINT:-http://garage:3900}"
OFFSITE_ACCESS_KEY_FILE="${OFFSITE_ACCESS_KEY_FILE:-/run/secrets/offsite_s3_access_key_id}"
OFFSITE_SECRET_KEY_FILE="${OFFSITE_SECRET_KEY_FILE:-/run/secrets/offsite_s3_secret_access_key}"

case "$RESTIC_REPOSITORY" in
  *garage:3900*)
    echo "restic-garage: refusing: RESTIC_REPOSITORY must be distinct from the Garage cluster (${GARAGE_S3_ENDPOINT})" >&2
    exit 1
    ;;
esac
if [ "$RESTIC_REPOSITORY" = "$GARAGE_S3_ENDPOINT" ]; then
  echo "restic-garage: refusing: RESTIC_REPOSITORY equals the Garage endpoint" >&2
  exit 1
fi

[ -d "$GARAGE_DATA_DIR" ] || { echo "restic-garage: missing Garage data directory ${GARAGE_DATA_DIR}" >&2; exit 1; }
[ -d "$GARAGE_META_DIR" ] || { echo "restic-garage: missing Garage metadata directory ${GARAGE_META_DIR}" >&2; exit 1; }
[ -d "$GARAGE_SNAPSHOTS_DIR" ] || { echo "restic-garage: missing Garage metadata snapshots directory ${GARAGE_SNAPSHOTS_DIR}" >&2; exit 1; }
[ -r "$RESTIC_PASSWORD_FILE" ] || { echo "restic-garage: RESTIC_PASSWORD_FILE is not readable" >&2; exit 1; }
[ -r "$OFFSITE_ACCESS_KEY_FILE" ] || { echo "restic-garage: offsite S3 access key file is not readable" >&2; exit 1; }
[ -r "$OFFSITE_SECRET_KEY_FILE" ] || { echo "restic-garage: offsite S3 secret key file is not readable" >&2; exit 1; }

# Ask the running Garage server to save a consistent metadata snapshot before the file copy; the
# snapshot lands under metadata_dir/snapshots and is included in the restic snapshot below.
GARAGE_CONFIG="${GARAGE_CONFIG:-/etc/garage/garage.toml}"
if ! garage -c "$GARAGE_CONFIG" meta snapshot; then
  echo "restic-garage: FAILED: garage meta snapshot did not create a consistent metadata snapshot" >&2
  exit 1
fi

# Offsite credentials are used for restic only; the Garage keys (AWS_* in the container env) are
# never passed to restic and the Garage endpoint env is unset so restic cannot reach Garage.
env -u AWS_ENDPOINT -u AWS_ENDPOINT_URL -u AWS_SESSION_TOKEN \
  AWS_ACCESS_KEY_ID="$(cat "$OFFSITE_ACCESS_KEY_FILE")" \
  AWS_SECRET_ACCESS_KEY="$(cat "$OFFSITE_SECRET_KEY_FILE")" \
  restic backup "$GARAGE_DATA_DIR" "$GARAGE_META_DIR" "$GARAGE_SNAPSHOTS_DIR" --tag garage-s3 --host cms-learn
