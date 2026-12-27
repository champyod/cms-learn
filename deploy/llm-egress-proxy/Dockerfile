# Minimal LLM HTTPS egress proxy with post-DNS public-IP filtering (ADR 0086).
# Reuses the repository's digest-pinned debian:trixie-slim image; stdlib Python only.
FROM debian:trixie-slim@sha256:f6b08b09a05725f9431502d3b5714f5c4576e82c1a84fa1debe0c24a7e0c3ec4

RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates python3 \
 && rm -rf /var/lib/apt/lists/*

COPY proxy.py /usr/local/bin/llm-egress-proxy.py
RUN chmod 0555 /usr/local/bin/llm-egress-proxy.py

USER 10001:10001
ENTRYPOINT ["python3", "/usr/local/bin/llm-egress-proxy.py"]
