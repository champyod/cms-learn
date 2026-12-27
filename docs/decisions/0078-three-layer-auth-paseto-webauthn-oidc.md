# 0078 Three-layer auth with `PASETO v4.public`, WebAuthn, and school OIDC

Status: accepted · partially superseded by 0087

## Context

Browser sessions, programmatic API clients, and East-West service hops have different threat models.
A single bearer JWT format cannot simultaneously provide instant browser revocation, zero-DB local
East-West verification, and safe multi-tab rotation without trade-offs.

## Decision

Adopt a strict three-layer authentication architecture owned by `auth`:

1. **Layer 1 (Browser)**: Opaque `__Host-` cookie (`HttpOnly; Secure; SameSite=Lax`), 15-30 minute
   silent rotation plus immediate rotation on auth or privilege changes, 10s multi-tab grace window
   (applied atomically inside one DB update), family/lineage reuse theft detection (revoking the full
   family and emitting `cms.domain.auth.session_theft`), and layered CSRF protection
   (`SameSite=Lax` + `Sec-Fetch-Site` Fetch Metadata + `Origin` fallback when absent + Synchronizer
   Token). `SessionContext` never leaks `csrf_token_hash` to `gateway`.
2. **Layer 2 (`/api/v1`)**: Fine-grained expiring prefixed/checksummed PATs (`cmsl_pat_...`, 32B
   hash at rest, max TTL 366 days) and OAuth 2.1 (`PKCE S256` strictly enforced via single-use
   `oauth_authorization_codes`, `EdDSA` JWT + `JWKS`, rotating refresh tokens). Effective
   capabilities are strictly the intersection of live principal capabilities AND token scopes.
3. **Layer 3 (East-West)**: `step-ca` 24h mTLS peer certificates paired with locally verified
   `PASETO v4.public` assertions (`Ed25519` via `libsodium` + an audited PASETO v4 PAE framing
   module verified against official PASETO v4 test vectors). Claim schema:
   `{iss, aud, sub, actor_kind, caps, iat, exp, jti, peer_san, kid}` bound to the mTLS peer SAN;
   `MintServiceAssertion` is restricted strictly to mTLS peers `{"gateway", "control", "generator"}`
   with TTL capped at 300s (default 60s, max clock skew 5s).

Sign-in supports Argon2id (NIST SP 800-63B-4), Passkeys (WebAuthn), envelope-encrypted TOTP fallback
(`totp_factors`), single-use recovery codes, 10-15 minute admin step-up elevation, rate limiting and
lockout/backoff on credential endpoints, and optional multi-provider school OIDC SSO requiring
`email_verified = true` and matching organization `oidc_domain` before linking to an existing
principal. `signing_keys` private keys are envelope-encrypted with `XChaCha20-Poly1305` and
canonical AAD. Authorization uses a shared C++26 Capability-RBAC + Scoped-ABAC library paired with
exact PostgreSQL visibility filtering.

```mermaid
sequenceDiagram
  autonumber
  participant Tab1 as Browser Tab 1
  participant Tab2 as Browser Tab 2
  participant Auth as auth (cms_auth)
  participant NATS as NATS CMS_DOMAIN_EVENTS

  Tab1->>Auth: RotateBrowserSession (token T1)
  Auth->>Auth: Atomic UPDATE T1 rotated with 10s grace_until, insert T2
  Auth-->>Tab1: Set-Cookie __Host-=T2
  Tab2->>Auth: Request with T1 inside 10s grace
  Auth-->>Tab2: Grace hit (valid, return T2)
  Note over Tab2,Auth: Replay of T1 after grace_until triggers theft detection
  Auth->>Auth: Revoke entire session family_id
  Auth->>NATS: Emit SessionTheftDetectedEvent
```

## Rejected Alternatives

- **Browser JWT cookies**: complicate immediate revocation, privilege-change rotation, and theft
  lineage tracking.
- **Unauthenticated plaintext gRPC inside Docker bridge**: trusts network position instead of
  cryptographic workload identity.
- **Mandatory external IdP only**: locks out independent learners and schools without managed SSO.
- **Unverified hand-rolled Ed25519 token envelope**: PASETO v4 framing must pass official test
  vectors through a single audited module.

## Flip Conditions

- Hardware-backed HSM/KMS becomes mandatory for `PASETO` or `JWKS` signing keys.
- Multi-region deployment requires regional `auth` read replicas for Layer 1 session checks.

## Consequences

- Browser session theft is bounded and detectable within one rotation cycle.
- Backend services authorize East-West hops in microseconds without round-tripping to `auth` on every
  nested call.
