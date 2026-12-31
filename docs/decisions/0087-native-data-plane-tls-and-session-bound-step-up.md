# 0087 Native data-plane TLS, segmented networks, and session-bound `step_up_exp`

Status: accepted · Supersedes: ADR 0078, ADR 0084

(Partially supersedes ADR 0078 gateway arbitrary principal minting and step-up assertion claims, and ADR 0084 single flat `internal` network and cleartext data stores; ADR 0092 separately amends ADR 0084 telemetry and edge proxy rules.)

## Context

In the Wave 7 implementation, PostgreSQL, NATS, Valkey, and Garage S3 all speak cleartext on one flat `internal` bridge, and zero services mount NATS or Valkey client credentials despite server config files referencing them. Even with `tls=true`, `services/judge/src/s3_http.cpp` omits certificate hostname verification (`SSL_set1_host`).

On the East-West gRPC plane, `PASETO v4.public` omits a `step_up_exp` claim, `services/control/src/grpc_service.cpp` unconditionally marks every `admin` assertion as `step_up_elevated = true`, and `services/auth/src/mint_scope.cpp` allows `gateway` to mint assertions for any active admin without checking a live session or MFA step-up. Additionally, `AssertionServerInterceptor` calls `Proceed()` before rewriting unauthenticated responses to `PERMISSION_DENIED`, `core/include/cms/rpc/server.hpp` defaults `allowed_peer_sans` to all five services, and `step-ca-issuer` runs as `root` with `step-ca-data:ro` while rotating certs with two non-atomic `mv` commands.

## Decision

1. **Native TLS everywhere inside the data plane**:
   - PostgreSQL: enable `ssl = on`, `hostssl` in `pg_hba.conf`, and `sslmode=verify-full` across all service DSNs using `step-ca` certs.
   - NATS and Valkey: enable TLS using `step-ca` certs with per-service client credentials and ACLs (`judge-broker` may only consume `CMS_JUDGE_JOBS` and publish `cms.judge.events.*`; `gateway` holds read-only `cms.judge.events.submission.>` only).
   - Garage S3: terminate TLS via one lightweight internal TLS proxy carrying a `step-ca` cert, enforce `SSL_set1_host` in S3 clients, and issue separate per-bucket Garage keys (`walg-writer`, `bank-rw`, `submission-rw`, `judge-ro`, `generator-rw`).
2. **Segmented Compose networks**: replace the single flat `internal` bridge with `edge`, `app-net`, `data-net`, `judge-net`, and `obs-net`. `gateway` sits only on `edge` and `app-net` (cannot route to PostgreSQL or Garage); `database` sits strictly on `data-net` (zero egress).
3. **Session-bound `PASETO v4.public` with `step_up_exp`**:
   - `VerifyBrowserSession` and `IntrospectApiCredential` bind minted assertions to the live session or API credential and embed `step_up_exp` (0 for Layer-2 PAT/OAuth and non-elevated browser sessions) and `auth_method`.
   - `MintServiceAssertion` rejects arbitrary human-subject minting unless validated against a live `session_id` / `credential_id` belonging to `subject`.
   - `control` and `auth` enforce `claims.step_up_exp > now` on privileged mutations instead of trusting `ActorKind::admin`.
4. **Fail-closed gRPC enforcement & CA rotation hygiene**:
   - Reject unauthenticated RPCs in a `grpc::AuthMetadataProcessor` (or before handler invocation) rather than calling `Proceed()` first.
   - Change default `allowed_peer_sans` in `core/include/cms/rpc/server.hpp` to empty (fail-closed) so every service explicitly declares its exact callers.
   - Run `step-ca-issuer` as `10001:10001` mounting only `root_ca.crt` (never `step-ca-data`) and rotate cert/key pairs via atomic symlink swap.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Edge Zone
    participant GW as cms-gateway (edge + app-net)
  end
  box App Zone (app-net)
    participant Auth as cms-auth
    participant Ctrl as cms-control
  end
  box Data Zone (data-net, TLS + ACLs)
    participant Data as Postgres / NATS / Valkey / Garage TLS
  end

  GW->>Auth: VerifyBrowserSession(cookie, target_service="control")
  Auth->>Auth: Load live session + DB step_up_expires_at
  Auth-->>GW: PASETO v4 with step_up_exp=0 (or live expiry) + auth_method
  GW->>Ctrl: PutSealedSecret (mTLS + PASETO)
  Ctrl->>Ctrl: AuthMetadataProcessor rejects invalid/missing auth BEFORE handler
  Ctrl--xGW: PERMISSION_DENIED when step_up_exp <= now
  GW--xData: Unreachable from app-net (no route to Postgres/Garage)
  Ctrl->>Data: TLS verify-full + per-service ACL credentials
```

## Rejected Options

- **Option B — Sidecar mTLS proxies (Ghostunnel/Envoy) in front of every data store**: avoids C++ TLS socket code, rejected because 4–8 extra sidecar containers add ~200 MiB RAM and complicate single-server Compose debugging.
- **Option C — Single-host cleartext bridge waiver with ACLs + segmented networks**: lowest transport work, rejected because traffic stays unencrypted on the bridge and blocks clean multi-host splitting later.

## Flip Conditions

- Flips to sidecar mTLS proxies if C++ TLS client maintenance becomes costlier than running ~6 extra sidecar containers.
- Flips to cleartext bridge waiver only for a permanently single-host deployment where bridge sniffing is formally out of scope.
