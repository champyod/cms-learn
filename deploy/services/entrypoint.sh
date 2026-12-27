#!/bin/sh
# Shared runtime entrypoint for the eight C++26 services.
# Loads per-service secrets from mounted files without passing them through compose env/argv.
set -eu

if [ -r /run/secrets/db_password ]; then
  install -m 600 /run/secrets/db_password /run/cmslearn/db.pgpass
  export PGPASSFILE=/run/cmslearn/db.pgpass
fi

if [ -r /run/secrets/s3_access_key_id ] && [ -r /run/secrets/s3_secret_access_key ]; then
  AWS_ACCESS_KEY_ID="$(cat /run/secrets/s3_access_key_id)"
  AWS_SECRET_ACCESS_KEY="$(cat /run/secrets/s3_secret_access_key)"
  export AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY
fi

if [ -r /run/secrets/generator_seal_key ] && [ -z "${CMS_GENERATOR_SEAL_KEY_FILE:-}" ]; then
  export CMS_GENERATOR_SEAL_KEY_FILE=/run/secrets/generator_seal_key
fi

service="${CMS_SERVICE:-gateway}"
exec "/usr/local/bin/cms_${service}" "$@"
