# 0092 Legacy monolith retirement, thin OTLP exporter, and direct-edge XFF lock

Status: accepted · Supersedes: ADR 0084

(Partially supersedes ADR 0084 `opentelemetry-cpp` SDK requirement, in-box `obs-apm` Compose placement, and `private_ranges` edge proxy trust; ADR 0087 separately amends ADR 0084 network segmentation and data-plane TLS.)

## Context

Three operational defects undermine CI signal, observability, and edge rate limiting:
1. **Legacy monolith drag (36,384 LOC / 250 files)**: `api/`, `bank/`, `judge/`, `deploy/schema/`, and `api/vcpkg.json` coexist beside `services/*`. `tools/cpp/gate.ts` (`cppSources`) scans `api/` and `judge/` while skipping `services/` and `generator/`; `check:island` audits dead Inja `api/templates/task.html`; CI's `cpp-full` still boots retired SeaweedFS + `pgschema` + `vcpkg`.
2. **Ghost observability & `bootstrap` collision**: zero C++ services emit OTLP (`core/src/obs/observability.cpp` never drains `SpanQueue`, and `collector-lean.yaml` listens on OTLP only), yet `deploy/obs-guard.sh` requires 2.1–6.8 GiB of telemetry containers and rejects `COMPOSE_PROFILES=obs-lean,bootstrap`.
3. **Edge XFF spoofing & NAT global auth lockout**: `deploy/Caddyfile` trusts `private_ranges` while keying `/auth/*` rate limits (`20/min`) on `{remote_host}`, `services/gateway/src/client_ip.cpp` defaults to trusting all RFC 1918 ranges, and `services/auth/src/auth_grpc_sessions.cpp` stores login limiters in process-local RAM — allowing spoofed XFF evasion and weaponizable victim-account hard lockouts (or global NAT lockouts).

## Decision

1. **Two-commit hard-cutover legacy retirement**:
   - Commit 1: repoint `check:island` onto rendered `services/gateway` solver HTML, expand `cppSources` in `tools/cpp/gate.ts` to cover `core/`, `db/`, `services/`, `generator/`, `cmsctl/`, and `references/`, move `generator` live suites onto `services/generator/migrations/`, and move `generator` off `vcpkg` onto pinned source deps.
   - Commit 2: remove `api/`, `bank/`, `judge/`, `deploy/schema/`, `api/vcpkg.json`, SeaweedFS CI, and retired Inja/isolate gates (`check:templates`, legacy `check:judge`), leaving one unified CMake preset matrix (`safety`, `release`, `tidy`) with zero `CMS_WAVE1_STANDALONE` fork.
2. **Thin `core/` OTLP/HTTP exporter + `obs-apm` overlay**:
   - Implement a compact OTLP/HTTP protobuf exporter in `core/src/obs/` reusing existing `libcurl` + `protobuf` (draining `SpanQueue` + RED metrics/logs to `OTEL_EXPORTER_OTLP_ENDPOINT`), avoiding the heavy `opentelemetry-cpp` SDK build.
   - Keep `obs-lean` as the core Compose observability profile, move 6.8 GiB `obs-apm` (SigNoz + ClickHouse) into an opt-in `deploy/docker-compose.apm.yml` overlay, and update `deploy/obs-guard.sh` to ignore the `bootstrap` profile token.
3. **Direct-edge XFF lock + TLS Valkey auth rate limits**:
   - Remove `trusted_proxies static private_ranges` from direct-edge `deploy/Caddyfile`, overwrite incoming `X-Forwarded-For` with `{remote_host}`, and pin `CMS_GATEWAY_TRUSTED_PROXIES` strictly to the Caddy subnet/IP (enforced in `tools/check-deploy.sh`).
   - Move `auth` login and step-up rate limiters into authenticated TLS Valkey (`data-net`) and drop unauthenticated IP-rotatable victim-account hard lockouts.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Untrusted Edge
    participant Client as Client (or Spoofed XFF)
    participant Caddy as Caddy (direct-edge)
  end
  box App & Auth Zone
    participant GW as cms-gateway (pinned Caddy CIDR)
    participant Auth as cms-auth
  end
  box Data & Telemetry
    participant VK as Valkey (TLS + ACL)
    participant OTel as obs-lean OTel Collector
  end

  Client->>Caddy: POST /auth/login (forged X-Forwarded-For)
  Caddy->>GW: Overwrites X-Forwarded-For={remote_host} (no private_ranges trust)
  GW->>Auth: Real client IP forwarded to CreateBrowserSession
  Auth->>VK: Atomic rate-limit check (no RAM state, no victim-account hard lock)
  GW->>OTel: Thin core/ OTLP/HTTP protobuf batch export (traces + metrics + logs)
```

## Rejected Options

- **Option B — Quarantine `legacy/` + full `opentelemetry-cpp` SDK + both obs profiles in main Compose**: rejected due to permanent 36k LOC drag, heavy `opentelemetry-cpp` build/pin cost, and 11 telemetry containers in core Compose.
- **Option C — Hard legacy cutover + Prometheus `/metrics` and JSON logs only**: smallest RAM footprint (~500 MiB), rejected because it drops visual distributed trace waterfalls across gRPC and NATS hops.

## Flip Conditions

- Flips to full `opentelemetry-cpp` SDK if custom OTLP/HTTP subset maintenance outweighs the SDK build cost.
- Flips to metrics/logs only on `<= 8 GB` RAM servers where distributed trace waterfalls are unnecessary.
- Flips from direct-edge Caddy to pinned upstream LB CIDR when placed behind a CDN or external load balancer.
