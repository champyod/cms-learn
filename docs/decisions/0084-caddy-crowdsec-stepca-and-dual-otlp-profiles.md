# 0084 Caddy, CrowdSec, `step-ca` mTLS, and dual OTLP observability profiles

Status: accepted · partially superseded by 0087, 0092

## Context

Small single-server deployments need lightweight metrics/logs/traces without exhausting host RAM,
while larger deployments may want full APM drill-down. Meanwhile, student code submissions frequently
contain strings (`SELECT`, `../`, `<script>`) that aggressive default WAF rule sets falsely block.

## Decision

Standardize edge security, internal PKI, and vendor-neutral observability:

- **Edge (Caddy + CrowdSec)**: Caddy handles auto-ACME TLS 1.3 and strict CSP/HSTS headers, paired
  with **CrowdSec** (MIT engine + free community Hub rules only; no commercial Console/CTI dependency)
  using `crowdsecurity/appsec-virtual-patching`.
  - **Exempted body-inspection routes** (preventing false positives on code/content):
    `POST /submissions`, `/api/v1/submissions`, bulk roster CSV import, and task statement or
    announcement authoring.
  - **Compensating controls on exempted routes**: strict body-size caps (1 MiB source / 2 MiB CSV),
    MIME/UTF-8 validation, per-IP and per-user rate limits, and HTML/MathML sanitization.
- **Internal PKI**: `step-ca` issues 24h mTLS leaf certificates rotated on disk and reloaded via
  `grpc++` `FileWatcherCertificateProvider` with zero `docker.sock` mounting in application
  containers.
- **Observability**: Every service emits vendor-neutral `opentelemetry-cpp` telemetry and structured
  JSON `spdlog` logs carrying `trace_id`/`span_id` to `otel-collector:4317`, using a bounded
  non-blocking export queue that drops oldest spans and increments an export-drop counter if
  `otel-collector` is unreachable.
- **Two Mutually Exclusive Profiles (`COMPOSE_PROFILES` in `deploy/.env`)**:
  - `obs-lean`: VictoriaMetrics/VictoriaLogs/VictoriaTraces **Community Edition** (Apache-2.0) +
    Grafana OSS (**AGPL-3.0**, unmodified standalone container). Target budget: <= 2.5 GiB RAM,
    14d logs/traces, 30d metrics.
  - `obs-apm`: SigNoz + ClickHouse. Target budget: <= 8 GiB RAM, 14d traces/logs, 30d metrics.
  - **Guard matrix**: Startup guard fails loudly if both profiles are enabled, if an unknown profile
    is named, or if `COMPOSE_PROFILES` is empty in production.

## Rejected Alternatives

- **Run both stacks or hardcode Prometheus/Jaeger only**: wastes memory or couples services to one
  telemetry backend.
- **Mount `docker.sock` for certificate reload or container discovery**: grants near-root host
  control to service containers.
- **Blanket default OWASP CRS rules on submission routes**: causes constant false positives on
  legitimate C++/Python/SQL-themed Olympiad solutions.

## Flip Conditions

- Fleet moves to Kubernetes/orchestrator-managed SPIFFE/SPIRE identities replacing on-host
  `step-ca` disk rotation.

## Consequences

- Services stay telemetry-vendor-neutral behind `otel-collector:4317`.
- Operators choose lean RAM footprint or full APM via one validated environment variable without
  risking collector stalls crashing request handlers.
