# PostgreSQL 18 with WAL-G for continuous WAL archiving (ADR 0085).
# The base image is digest-pinned; WAL-G is installed by the shared pinned routine.
# Build context is deploy/ so walg/install-walg.sh is shared with deploy/backup/Dockerfile.
FROM postgres:18.6@sha256:e3d24f6906d0760bf4da0dae872415391ededefad23fd471c47dc53b0ddf3c42

ARG WALG_VERSION=3.0.10
ARG WALG_SHA256=5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4
ARG WALG_ASSET=wal-g-pg-22.04-amd64

COPY walg/install-walg.sh /usr/local/bin/install-walg.sh
RUN apt-get update \
 && apt-get install -y --no-install-recommends curl ca-certificates \
 && WALG_VERSION="${WALG_VERSION}" WALG_SHA256="${WALG_SHA256}" WALG_ASSET="${WALG_ASSET}" \
      sh /usr/local/bin/install-walg.sh \
 && rm -f /usr/local/bin/install-walg.sh \
 && rm -rf /var/lib/apt/lists/*

# The official entrypoint skips its root chown/gosu path when started non-root; the volume and the
# pgdata directory are owned by postgres here, so the service runs as the postgres user.
RUN mkdir -p /var/lib/postgresql/data/pgdata \
 && chown -R postgres:postgres /var/lib/postgresql
USER postgres
