-- migrate:up
-- Short-lived interactive login challenges (TOTP login, passkey registration/assertion) and
-- pending OIDC authorize state (CSRF state, nonce, PKCE verifier) resolved on callback.

CREATE TABLE auth_challenges (
  id uuid PRIMARY KEY,
  kind text NOT NULL,
  principal_id uuid,
  challenge bytea NOT NULL,
  user_agent text NOT NULL DEFAULT '',
  client_ip inet,
  expires_at timestamptz NOT NULL,
  consumed_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT auth_challenges_kind_check CHECK (kind IN ('totp_login', 'passkey_register', 'passkey_assertion')),
  CONSTRAINT auth_challenges_principal_fkey FOREIGN KEY (principal_id) REFERENCES principals (id) ON DELETE CASCADE,
  CONSTRAINT auth_challenges_challenge_len_check CHECK (octet_length(challenge) = 32),
  CONSTRAINT auth_challenges_expiry_check CHECK (expires_at > created_at)
);

CREATE INDEX auth_challenges_principal_idx ON auth_challenges (principal_id);
CREATE INDEX auth_challenges_expires_idx ON auth_challenges (expires_at);

CREATE TABLE oidc_auth_states (
  state_hash bytea PRIMARY KEY,
  provider_id text NOT NULL,
  redirect_uri text NOT NULL,
  return_to text NOT NULL DEFAULT '',
  nonce text NOT NULL,
  pkce_verifier text NOT NULL,
  client_ip inet,
  expires_at timestamptz NOT NULL,
  consumed_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT oidc_auth_states_hash_len_check CHECK (octet_length(state_hash) = 32),
  CONSTRAINT oidc_auth_states_provider_nonempty CHECK (length(btrim(provider_id)) > 0),
  CONSTRAINT oidc_auth_states_redirect_nonempty CHECK (length(btrim(redirect_uri)) > 0),
  CONSTRAINT oidc_auth_states_nonce_nonempty CHECK (length(btrim(nonce)) > 0),
  CONSTRAINT oidc_auth_states_verifier_len_check CHECK (length(pkce_verifier) BETWEEN 43 AND 128),
  CONSTRAINT oidc_auth_states_expiry_check CHECK (expires_at > created_at AND expires_at <= created_at + interval '15 minutes')
);

CREATE INDEX oidc_auth_states_expires_idx ON oidc_auth_states (expires_at);

GRANT SELECT, INSERT, UPDATE, DELETE ON auth_challenges TO cms_auth_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON oidc_auth_states TO cms_auth_app;

-- migrate:down
DROP TABLE oidc_auth_states;
DROP TABLE auth_challenges;
