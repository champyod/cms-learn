#!/bin/sh
# Single WAL-G install routine shared by the postgres and backup Dockerfiles.
# WAL-G is pinned by release version and SHA-256; the asset is verified before extraction.
set -eu

WALG_VERSION="${WALG_VERSION:-3.0.10}"
WALG_SHA256="${WALG_SHA256:-5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4}"
WALG_ASSET="${WALG_ASSET:-wal-g-pg-22.04-amd64}"
SRC="/usr/local/src/${WALG_ASSET}.tar.gz"

mkdir -p /usr/local/src
curl -fsSL -o "$SRC" \
  "https://github.com/wal-g/wal-g/releases/download/v${WALG_VERSION}/${WALG_ASSET}.tar.gz"
echo "${WALG_SHA256}  ${SRC}" | sha256sum -c -
tar -xzf "$SRC" -C /usr/local/bin "${WALG_ASSET}"
install -m 0555 "/usr/local/bin/${WALG_ASSET}" /usr/local/bin/wal-g
rm -f "/usr/local/bin/${WALG_ASSET}" "$SRC"
