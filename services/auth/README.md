# Auth

The Wave 2 identity service. It serves browser sessions, passkeys (WebAuthn), password and TOTP
sign-in, OIDC, OAuth credential exchange, API credentials, and East-West PASETO v4.public
assertion minting and JWKS over mTLS gRPC (`/cms.v1.AuthService/*`).

## WebAuthn attestation policy

WebAuthn registration uses the non-attestation policy:

- `parse_attestation_object` accepts only `fmt = "none"`. The `attStmt` map is kept opaque and is
  never verified; no attestation statement is validated.
- Any other `fmt` (`packed`, `tpm`, `android-key`, or an unknown value) is rejected with
  `invalid_argument` naming the unsupported format. A missing or duplicate `fmt` key is rejected.
- Authenticator data validation is unchanged: challenge, origin, RP ID hash, UP/UV flags, attested
  credential data, and assertion signatures still fail closed.

The policy is exercised by `cms_auth_service_tests` (`tests/auth_service_test.cpp`) for accepted
`none`, rejected `packed`/`tpm`/unknown formats, missing `fmt`, duplicate `fmt`, and the
registration JSON path.

## Runtime configuration

Required keys are the shared `CMS_SERVICE=auth`, mTLS paths, and `DATABASE_URL`, plus the seal
master key for the active signing key. Auth-specific optional keys:

- `CMS_AUTH_WEBAUTHN_ORIGIN` (default `https://cms.example.edu`): browser origin; must be an
  `https://` origin.
- `CMS_AUTH_WEBAUTHN_RP_ID` (default: host of `CMS_AUTH_WEBAUTHN_ORIGIN`): RP ID; rejected when it
  is empty or contains `/` or whitespace.
- `CMS_AUTH_WEBAUTHN_REQUIRE_UV` (default `1`/`true`).
- `CMS_AUTH_OAUTH_AUDIENCE` (default `cms-api`): expected audience of OAuth-issued tokens.
- `CMS_AUTH_SIGNING_KID` (default `cms-auth-k1`), `CMS_AUTH_SESSION_TTL_SECONDS` (default 86400,
  range 300..2592000),
  `CMS_AUTH_DB_MAX_CONNECTIONS` (default 10, range 1..20),
  `CMS_AUTH_OIDC_PROVIDERS_FILE`, `CMS_AUTH_DEFAULT_LEARNER_CAPS`.

The auth server's default allowed peer SANs are `cms-gateway`, `cms-control`, `cms-generator`,
`cms-submission`, `cms-classroom`, and `cms-bank`. `cms-bank` is accepted as a `GetJwks` peer; the
`MintServiceAssertion` caller allowlist stays at the first five.
