-- migrate:up
-- cms_auth initial schema (PostgreSQL 15+). Application generates UUIDv7 primary keys.
-- Explicit least-privilege grants replace blanket ALTER DEFAULT PRIVILEGES.

CREATE TABLE principals (
  id uuid PRIMARY KEY,
  kind text NOT NULL,
  email text NOT NULL,
  display_name text NOT NULL,
  status text NOT NULL,
  preferred_locale text NOT NULL DEFAULT 'en',
  password_hash text,
  capabilities text[] NOT NULL DEFAULT ARRAY[]::text[],
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  closed_at timestamptz,
  CONSTRAINT principals_kind_check CHECK (kind IN ('learner', 'admin', 'service')),
  CONSTRAINT principals_status_check CHECK (status IN ('pending', 'active', 'suspended', 'closed')),
  CONSTRAINT principals_locale_check CHECK (preferred_locale IN ('en', 'th')),
  CONSTRAINT principals_email_nonempty CHECK (length(btrim(email)) > 0),
  CONSTRAINT principals_display_name_nonempty CHECK (length(btrim(display_name)) > 0),
  CONSTRAINT principals_closed_at_check CHECK ((status = 'closed') = (closed_at IS NOT NULL)),
  CONSTRAINT principals_capabilities_check CHECK (
    capabilities <@ ARRAY[
      'content:read', 'content:write', 'content:publish',
      'submission:read', 'submission:grade',
      'user:read', 'user:write', 'user:approve',
      'settings:read', 'settings:write', 'settings:secret_write',
      'infra:read', 'infra:write', 'audit:read', 'schema:apply',
      'generation:write', 'classroom:read', 'classroom:manage',
      'similarity:review'
    ]::text[]
  )
);

CREATE UNIQUE INDEX principals_email_active_idx ON principals (lower(email))
  WHERE status <> 'closed';

CREATE TABLE oidc_identities (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  provider_id text NOT NULL,
  subject text NOT NULL,
  email_verified boolean NOT NULL DEFAULT false,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT oidc_identities_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT oidc_identities_provider_subject_unique UNIQUE (provider_id, subject),
  CONSTRAINT oidc_identities_provider_nonempty CHECK (length(btrim(provider_id)) > 0),
  CONSTRAINT oidc_identities_subject_nonempty CHECK (length(btrim(subject)) > 0)
);

CREATE INDEX oidc_identities_principal_idx ON oidc_identities (principal_id);

CREATE TABLE webauthn_credentials (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  credential_id bytea NOT NULL,
  public_key_cose bytea NOT NULL,
  sign_count bigint NOT NULL DEFAULT 0,
  friendly_name text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  last_used_at timestamptz,
  CONSTRAINT webauthn_credentials_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT webauthn_credentials_credential_id_unique UNIQUE (credential_id),
  CONSTRAINT webauthn_credentials_sign_count_check CHECK (sign_count >= 0),
  CONSTRAINT webauthn_credentials_name_nonempty CHECK (length(btrim(friendly_name)) > 0)
);

CREATE INDEX webauthn_credentials_principal_idx ON webauthn_credentials (principal_id);

-- Envelope-encrypted TOTP shared secrets (XChaCha20-Poly1305 with canonical AAD).
CREATE TABLE totp_factors (
  principal_id uuid PRIMARY KEY,
  master_key_id text NOT NULL,
  key_version integer NOT NULL,
  cipher_algorithm text NOT NULL,
  wrapped_dek bytea NOT NULL,
  dek_nonce bytea NOT NULL,
  secret_ciphertext bytea NOT NULL,
  value_nonce bytea NOT NULL,
  aad_text text NOT NULL,
  enabled boolean NOT NULL DEFAULT false,
  verified_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT totp_factors_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT totp_factors_verified_check CHECK (NOT enabled OR verified_at IS NOT NULL),
  CONSTRAINT totp_factors_version_positive CHECK (key_version > 0),
  CONSTRAINT totp_factors_alg_check CHECK (cipher_algorithm = 'XChaCha20-Poly1305'),
  CONSTRAINT totp_factors_nonce_len_check CHECK (octet_length(dek_nonce) = 24 AND octet_length(value_nonce) = 24),
  CONSTRAINT totp_factors_dek_len_check CHECK (octet_length(wrapped_dek) = 48),
  CONSTRAINT totp_factors_ct_len_check CHECK (octet_length(secret_ciphertext) >= 16),
  CONSTRAINT totp_factors_aad_check CHECK (aad_text = ('totp:' || principal_id::text || '|' || key_version::text || '|' || master_key_id))
);

CREATE TABLE recovery_codes (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  code_hash bytea NOT NULL,
  used_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT recovery_codes_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT recovery_codes_hash_unique UNIQUE (principal_id, code_hash),
  CONSTRAINT recovery_codes_hash_len_check CHECK (octet_length(code_hash) = 32)
);

CREATE TABLE browser_sessions (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  family_id uuid NOT NULL,
  token_hash bytea NOT NULL,
  csrf_token_hash bytea NOT NULL,
  parent_session_id uuid,
  user_agent text NOT NULL DEFAULT '',
  client_ip inet,
  created_at timestamptz NOT NULL DEFAULT now(),
  rotated_at timestamptz,
  grace_until timestamptz,
  expires_at timestamptz NOT NULL,
  step_up_expires_at timestamptz,
  revoked_at timestamptz,
  revocation_reason text,
  CONSTRAINT browser_sessions_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT browser_sessions_parent_fkey FOREIGN KEY (parent_session_id) REFERENCES browser_sessions (id) ON DELETE SET NULL,
  CONSTRAINT browser_sessions_token_hash_unique UNIQUE (token_hash),
  CONSTRAINT browser_sessions_hash_len_check CHECK (octet_length(token_hash) = 32 AND octet_length(csrf_token_hash) = 32),
  CONSTRAINT browser_sessions_expiry_check CHECK (expires_at > created_at),
  CONSTRAINT browser_sessions_grace_check CHECK (grace_until IS NULL OR (rotated_at IS NOT NULL AND grace_until >= rotated_at)),
  CONSTRAINT browser_sessions_revocation_check CHECK ((revoked_at IS NULL) = (revocation_reason IS NULL))
);

CREATE INDEX browser_sessions_family_idx ON browser_sessions (family_id);
CREATE INDEX browser_sessions_principal_active_idx ON browser_sessions (principal_id, expires_at)
  WHERE revoked_at IS NULL;

CREATE TABLE personal_access_tokens (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  label text NOT NULL,
  token_prefix text NOT NULL,
  token_hash bytea NOT NULL,
  scopes text[] NOT NULL,
  expires_at timestamptz NOT NULL,
  last_used_at timestamptz,
  revoked_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT pat_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT pat_token_hash_unique UNIQUE (token_hash),
  CONSTRAINT pat_hash_len_check CHECK (octet_length(token_hash) = 32),
  CONSTRAINT pat_prefix_check CHECK (token_prefix ~ '^cmsl_pat_[A-Za-z0-9]{6,12}$'),
  CONSTRAINT pat_label_nonempty CHECK (length(btrim(label)) > 0),
  CONSTRAINT pat_scopes_nonempty CHECK (cardinality(scopes) > 0),
  CONSTRAINT pat_expiry_check CHECK (expires_at > created_at AND expires_at <= created_at + interval '366 days')
);

CREATE INDEX pat_principal_idx ON personal_access_tokens (principal_id);

CREATE TABLE oauth_clients (
  id text PRIMARY KEY,
  display_name text NOT NULL,
  redirect_uris text[] NOT NULL,
  allowed_scopes text[] NOT NULL,
  pkce_method text NOT NULL DEFAULT 'S256',
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT oauth_clients_pkce_check CHECK (pkce_method = 'S256'),
  CONSTRAINT oauth_clients_redirects_nonempty CHECK (cardinality(redirect_uris) > 0),
  CONSTRAINT oauth_clients_scopes_nonempty CHECK (cardinality(allowed_scopes) > 0)
);

-- Single-use PKCE S256 authorization codes bound to client, principal, redirect_uri, and challenge.
CREATE TABLE oauth_authorization_codes (
  code_hash bytea PRIMARY KEY,
  client_id text NOT NULL,
  principal_id uuid NOT NULL,
  redirect_uri text NOT NULL,
  code_challenge text NOT NULL,
  code_challenge_method text NOT NULL,
  scopes text[] NOT NULL,
  expires_at timestamptz NOT NULL,
  consumed_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT oauth_codes_client_fkey FOREIGN KEY (client_id) REFERENCES oauth_clients (id) ON DELETE CASCADE,
  CONSTRAINT oauth_codes_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT oauth_codes_hash_len_check CHECK (octet_length(code_hash) = 32),
  CONSTRAINT oauth_codes_pkce_method_check CHECK (code_challenge_method = 'S256'),
  CONSTRAINT oauth_codes_challenge_nonempty CHECK (length(btrim(code_challenge)) >= 43),
  CONSTRAINT oauth_codes_scopes_nonempty CHECK (cardinality(scopes) > 0),
  CONSTRAINT oauth_codes_expiry_check CHECK (expires_at > created_at AND expires_at <= created_at + interval '10 minutes')
);

CREATE TABLE oauth_refresh_tokens (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  client_id text NOT NULL,
  family_id uuid NOT NULL,
  token_hash bytea NOT NULL,
  scopes text[] NOT NULL,
  expires_at timestamptz NOT NULL,
  rotated_at timestamptz,
  revoked_at timestamptz,
  revocation_reason text,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT oauth_refresh_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT oauth_refresh_client_fkey FOREIGN KEY (client_id) REFERENCES oauth_clients (id) ON DELETE CASCADE,
  CONSTRAINT oauth_refresh_hash_unique UNIQUE (token_hash),
  CONSTRAINT oauth_refresh_hash_len_check CHECK (octet_length(token_hash) = 32),
  CONSTRAINT oauth_refresh_scopes_nonempty CHECK (cardinality(scopes) > 0),
  CONSTRAINT oauth_refresh_expiry_check CHECK (expires_at > created_at),
  CONSTRAINT oauth_refresh_revocation_check CHECK ((revoked_at IS NULL) = (revocation_reason IS NULL))
);

CREATE INDEX oauth_refresh_family_idx ON oauth_refresh_tokens (family_id);

-- Envelope-encrypted EdDSA signing keys backing PASETO v4.public and OAuth 2.1 JWKS.
CREATE TABLE signing_keys (
  kid text PRIMARY KEY,
  algorithm text NOT NULL,
  public_jwk jsonb NOT NULL,
  master_key_id text NOT NULL,
  key_version integer NOT NULL,
  cipher_algorithm text NOT NULL,
  wrapped_dek bytea NOT NULL,
  dek_nonce bytea NOT NULL,
  private_key_sealed bytea NOT NULL,
  value_nonce bytea NOT NULL,
  aad_text text NOT NULL,
  active boolean NOT NULL DEFAULT true,
  created_at timestamptz NOT NULL DEFAULT now(),
  retired_at timestamptz,
  CONSTRAINT signing_keys_algorithm_check CHECK (algorithm = 'EdDSA'),
  CONSTRAINT signing_keys_active_retired_check CHECK (active = (retired_at IS NULL)),
  CONSTRAINT signing_keys_version_positive CHECK (key_version > 0),
  CONSTRAINT signing_keys_cipher_check CHECK (cipher_algorithm = 'XChaCha20-Poly1305'),
  CONSTRAINT signing_keys_nonce_len_check CHECK (octet_length(dek_nonce) = 24 AND octet_length(value_nonce) = 24),
  CONSTRAINT signing_keys_dek_len_check CHECK (octet_length(wrapped_dek) = 48),
  CONSTRAINT signing_keys_ct_len_check CHECK (octet_length(private_key_sealed) >= 16),
  CONSTRAINT signing_keys_aad_check CHECK (aad_text = ('signing_key:' || kid || '|' || key_version::text || '|' || master_key_id))
);

CREATE TABLE idempotency_keys (
  caller_service text NOT NULL,
  rpc_name text NOT NULL,
  idempotency_key text NOT NULL,
  response_ref text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL,
  CONSTRAINT idempotency_keys_pkey PRIMARY KEY (caller_service, rpc_name, idempotency_key),
  CONSTRAINT idempotency_keys_expiry_check CHECK (expires_at > created_at)
);

CREATE INDEX idempotency_keys_expires_idx ON idempotency_keys (expires_at);

CREATE TABLE outbox_events (
  id uuid PRIMARY KEY,
  aggregate_type text NOT NULL,
  aggregate_id text NOT NULL,
  subject text NOT NULL,
  payload_proto_type text NOT NULL,
  payload_bytes bytea NOT NULL,
  request_id text NOT NULL DEFAULT '',
  traceparent text NOT NULL DEFAULT '',
  attempts integer NOT NULL DEFAULT 0,
  next_attempt_at timestamptz NOT NULL DEFAULT now(),
  last_error text,
  created_at timestamptz NOT NULL DEFAULT now(),
  published_at timestamptz,
  CONSTRAINT outbox_events_aggregate_type_nonempty CHECK (length(btrim(aggregate_type)) > 0),
  CONSTRAINT outbox_events_subject_nonempty CHECK (length(btrim(subject)) > 0),
  CONSTRAINT outbox_events_proto_type_nonempty CHECK (length(btrim(payload_proto_type)) > 0),
  CONSTRAINT outbox_events_attempts_nonneg CHECK (attempts >= 0),
  CONSTRAINT outbox_events_published_order CHECK (published_at IS NULL OR published_at >= created_at)
);

CREATE INDEX outbox_events_unpublished_idx ON outbox_events (next_attempt_at, id)
  WHERE published_at IS NULL;

-- Explicit least-privilege grants for cms_auth_app (zero DML on schema_migrations).
GRANT SELECT, INSERT, UPDATE ON principals TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON oidc_identities TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON webauthn_credentials TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON totp_factors TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON recovery_codes TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON browser_sessions TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE ON personal_access_tokens TO cms_auth_app;
GRANT SELECT ON oauth_clients TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON oauth_authorization_codes TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE ON oauth_refresh_tokens TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE ON signing_keys TO cms_auth_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_auth_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TABLE signing_keys;
DROP TABLE oauth_refresh_tokens;
DROP TABLE oauth_authorization_codes;
DROP TABLE oauth_clients;
DROP TABLE personal_access_tokens;
DROP TABLE browser_sessions;
DROP TABLE recovery_codes;
DROP TABLE totp_factors;
DROP TABLE webauthn_credentials;
DROP TABLE oidc_identities;
DROP TABLE principals;
