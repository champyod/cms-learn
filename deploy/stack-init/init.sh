#!/bin/sh
# Idempotent one-shot bootstrap for Garage S3 (layout, buckets, per-bucket least-privilege keys)
# and NATS JetStream (streams from deploy/nats/streams.json + DLQ advisory consumer).
set -eu

GARAGE_CONFIG="${GARAGE_CONFIG:-/etc/garage/garage.toml}"
GARAGE_BUCKET="${GARAGE_BUCKET:-cms-learn}"
STREAMS_FILE="${STREAMS_FILE:-/etc/cms-learn/nats/streams.json}"
KEYS_DIR="${GARAGE_KEYS_DIR:-/run/secrets/s3_keys}"
PHASE="${STACK_INIT_PHASE:-all}"

log() {
  printf '%s stack-init: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$*"
}

fail() {
  printf 'stack-init FAILED: %s\n' "$*" >&2
  exit 1
}

wait_garage() {
  attempt=0
  while [ "$attempt" -lt 40 ]; do
    if garage -c "$GARAGE_CONFIG" status >/dev/null 2>&1; then
      return 0
    fi
    attempt=$((attempt + 1))
    sleep 1
  done
  fail "garage did not become ready"
}

ensure_layout() {
  layout_out="$(garage -c "$GARAGE_CONFIG" layout show 2>&1)"
  version="$(printf '%s\n' "$layout_out" | sed -n 's/.*cluster layout version:[[:space:]]*\([0-9][0-9]*\).*/\1/ip' | head -n 1)"
  [ -n "$version" ] || fail "could not read garage layout version"
  if [ "$version" -gt 0 ]; then
    log "garage layout already at version ${version}"
    return 0
  fi
  node_id="$(garage -c "$GARAGE_CONFIG" node id | sed -n 's/^\([0-9a-f]\{64\}\)@.*/\1/p' | head -n 1)"
  [ -n "$node_id" ] || fail "could not determine garage node id"
  garage -c "$GARAGE_CONFIG" layout assign -z dc1 -c 1G "$node_id"
  garage -c "$GARAGE_CONFIG" layout apply --version 1
  log "garage layout assigned and applied (version 1)"
}

ensure_bucket() {
  bucket="$1"
  if garage -c "$GARAGE_CONFIG" bucket info "$bucket" >/dev/null 2>&1; then
    log "garage bucket ${bucket} exists"
    return 0
  fi
  garage -c "$GARAGE_CONFIG" bucket create "$bucket"
  log "garage bucket ${bucket} created"
}

ensure_key_import() {
  key_name="$1"
  id_file="${KEYS_DIR}/${key_name}.access_key_id"
  secret_file="${KEYS_DIR}/${key_name}.secret_access_key"
  [ -r "$id_file" ] || fail "missing key id file ${id_file}"
  [ -r "$secret_file" ] || fail "missing key secret file ${secret_file}"
  key_id="$(cat "$id_file")"
  key_secret="$(cat "$secret_file")"
  [ -n "$key_id" ] && [ -n "$key_secret" ] || fail "empty key material for ${key_name}"
  if garage -c "$GARAGE_CONFIG" key info "$key_id" >/dev/null 2>&1; then
    log "garage key ${key_name} exists"
    return 0
  fi
  garage -c "$GARAGE_CONFIG" key import -n "$key_name" --yes "$key_id" "$key_secret"
  log "garage key ${key_name} imported"
}

grant_bucket() {
  bucket="$1"
  key_name="$2"
  shift 2
  key_id="$(cat "${KEYS_DIR}/${key_name}.access_key_id")"
  garage -c "$GARAGE_CONFIG" bucket allow "$@" "$bucket" --key "$key_id"
  log "granted ${key_name} on bucket ${bucket} ($*)"
}

if [ "$PHASE" = "garage" ] || [ "$PHASE" = "all" ]; then
  # Copy bind-mounted garage secrets into a private 0600 directory when readable.
  if [ -r /run/secrets/garage_rpc_secret ] && [ -r /run/secrets/garage_admin_token ]; then
    install -m 600 /run/secrets/garage_rpc_secret /run/garage-secrets/rpc_secret
    install -m 600 /run/secrets/garage_admin_token /run/garage-secrets/admin_token
  fi

  wait_garage
  ensure_layout

  for bucket in "$GARAGE_BUCKET" submissions wal-g; do
    ensure_bucket "$bucket"
  done

  for key_name in walg-writer bank-rw submission-rw judge-ro generator-rw; do
    ensure_key_import "$key_name"
  done

  # Strict per-bucket least-privilege isolation (ADR 0086, ADR 0087):
  # WAL-G bucket is accessible solely to walg-writer; judge-ro is read-only on task/source buckets.
  grant_bucket wal-g walg-writer --read --write --owner
  grant_bucket "$GARAGE_BUCKET" bank-rw --read --write --owner
  grant_bucket submissions submission-rw --read --write --owner
  grant_bucket "$GARAGE_BUCKET" judge-ro --read
  grant_bucket submissions judge-ro --read
  grant_bucket "$GARAGE_BUCKET" generator-rw --read --write
fi

if [ "$PHASE" = "nats" ] || [ "$PHASE" = "all" ]; then
  # Bootstrap NATS JetStream streams and DLQ advisory consumer over TLS.
  python3 /usr/local/bin/nats_bootstrap.py --streams "$STREAMS_FILE"
fi
log "stack-init complete"
