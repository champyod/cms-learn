# One-shot idempotent stack-init container: Garage layout/buckets/per-bucket keys and NATS
# JetStream TLS stream bootstrap + DLQ advisory bridge binding (ADR 0088, ADR 0091).
FROM dxflrs/garage:v2.1.0@sha256:4c9b34c113e61358466e83fd6e7d66e6d18657ede14b776eb78a93ee8da7cf6a AS garage
FROM debian:trixie-slim@sha256:f6b08b09a05725f9431502d3b5714f5c4576e82c1a84fa1debe0c24a7e0c3ec4

RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates python3 \
 && rm -rf /var/lib/apt/lists/*

COPY --from=garage /garage /usr/local/bin/garage
COPY stack-init/init.sh /usr/local/bin/stack-init.sh
COPY stack-init/nats_bootstrap.py /usr/local/bin/nats_bootstrap.py
RUN chmod 0555 /usr/local/bin/stack-init.sh /usr/local/bin/nats_bootstrap.py

USER 10001:10001
ENTRYPOINT ["/usr/local/bin/stack-init.sh"]
