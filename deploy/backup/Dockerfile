# Backup sidecar: WAL-G continuous offsite mirror, base backups, and restic snapshots of Garage S3.
# Base images are digest-pinned; WAL-G is installed by the shared pinned routine.
# Build context is deploy/ so walg/install-walg.sh is shared with deploy/postgres/Dockerfile.
FROM restic/restic:0.18.0@sha256:4cf4a61ef9786f4de53e9de8c8f5c040f33830eb0a10bf3d614410ee2fcb6120 AS restic
FROM dxflrs/garage:v2.1.0@sha256:4c9b34c113e61358466e83fd6e7d66e6d18657ede14b776eb78a93ee8da7cf6a AS garage

FROM postgres:18.6@sha256:e3d24f6906d0760bf4da0dae872415391ededefad23fd471c47dc53b0ddf3c42

ARG WALG_VERSION=3.0.10
ARG WALG_SHA256=5dac31ca337fda10a0e22cf722ee751cd64d4b972fb99fe3cedac1f73f5a2fa4
ARG WALG_ASSET=wal-g-pg-22.04-amd64

COPY walg/install-walg.sh /usr/local/bin/install-walg.sh
RUN apt-get update \
 && apt-get install -y --no-install-recommends awscli ca-certificates curl \
 && WALG_VERSION="${WALG_VERSION}" WALG_SHA256="${WALG_SHA256}" WALG_ASSET="${WALG_ASSET}" \
      sh /usr/local/bin/install-walg.sh \
 && rm -f /usr/local/bin/install-walg.sh \
 && rm -rf /var/lib/apt/lists/*

COPY --from=restic /usr/bin/restic /usr/local/bin/restic
COPY --from=garage /garage /usr/local/bin/garage
COPY backup/run.sh backup/wal-mirror.sh backup/restic-garage.sh backup/restic-prune.sh backup/wal-g-basebackup.sh backup/restore-drill.sh backup/health.sh /usr/local/bin/
RUN chmod 0555 /usr/local/bin/run.sh /usr/local/bin/wal-mirror.sh /usr/local/bin/restic-garage.sh \
      /usr/local/bin/restic-prune.sh /usr/local/bin/wal-g-basebackup.sh /usr/local/bin/restore-drill.sh \
      /usr/local/bin/health.sh \
 && mkdir -p /backups \
 && chown postgres:postgres /backups

USER postgres

HEALTHCHECK --interval=5m --timeout=10s --start-period=60s --retries=2 \
    CMD ["/usr/local/bin/health.sh"]

ENTRYPOINT ["/usr/local/bin/run.sh"]
