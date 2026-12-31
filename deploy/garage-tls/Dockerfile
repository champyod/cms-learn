# Minimal internal TLS 1.3 terminator for Garage S3 (ADR 0087).
# Reuses the repository's digest-pinned Caddy 2.11.7 image without CrowdSec plugins.
FROM caddy:2.11.7@sha256:36c24ad91a7ff7bc4c87fe22bfa8df3c4b18da0773d73fc12ee2c52b98c0bb7e

RUN setcap -r /usr/bin/caddy \
 && [ -z "$(getcap /usr/bin/caddy)" ] \
 && mkdir -p /data /config \
 && chown -R 10001:10001 /data /config

USER 10001:10001
