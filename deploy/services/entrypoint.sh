#!/bin/sh
# Shared runtime entrypoint for the eight C++26 services.
# A database-backed service gets its password only through the mounted secret file; libpq reads the
# 0600 copy named by PGPASSFILE. Gateway and judge have no database secret and skip this step.
set -eu

if [ -r /run/secrets/db_password ]; then
  install -m 600 /run/secrets/db_password /run/cmslearn/db.pgpass
  export PGPASSFILE=/run/cmslearn/db.pgpass
fi

service="${CMS_SERVICE:-gateway}"
exec "/usr/local/bin/cms_${service}" "$@"
