-- migrate:up
-- cms_control initial schema (PostgreSQL 15+): desired-state config Plan/Diff/Apply/Rollback,
-- envelope-encrypted secrets (XChaCha20-Poly1305), hash-chained monthly RANGE-partitioned
-- audit.audit_log in a dedicated schema, and Ed25519-signed checkpoints.
-- Explicit least-privilege grants replace blanket ALTER DEFAULT PRIVILEGES.

CREATE TABLE config_versions (
  version bigint PRIMARY KEY,
  snapshot_json jsonb NOT NULL,
  snapshot_digest_sha256 text NOT NULL,
  applied_by_kind text NOT NULL,
  applied_by_id text NOT NULL,
  reason text NOT NULL,
  rolled_back_from_version bigint,
  applied_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT config_versions_positive CHECK (version > 0),
  CONSTRAINT config_versions_digest_hex CHECK (snapshot_digest_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT config_versions_actor_kind_check CHECK (applied_by_kind IN ('learner', 'admin', 'service', 'peer_unix')),
  CONSTRAINT config_versions_reason_nonempty CHECK (length(btrim(reason)) > 0),
  CONSTRAINT config_versions_rollback_fkey FOREIGN KEY (rolled_back_from_version) REFERENCES config_versions (version) ON DELETE RESTRICT
);

CREATE TABLE config_plans (
  id uuid PRIMARY KEY,
  base_version bigint NOT NULL,
  desired_config_json jsonb NOT NULL,
  diff_json jsonb NOT NULL,
  plan_digest_sha256 text NOT NULL,
  summary text NOT NULL,
  status text NOT NULL DEFAULT 'planned',
  created_by_kind text NOT NULL,
  created_by_id text NOT NULL,
  applied_version bigint,
  created_at timestamptz NOT NULL DEFAULT now(),
  applied_at timestamptz,
  CONSTRAINT config_plans_digest_hex CHECK (plan_digest_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT config_plans_status_check CHECK (status IN ('planned', 'applied', 'superseded', 'rejected')),
  CONSTRAINT config_plans_base_fkey FOREIGN KEY (base_version) REFERENCES config_versions (version) ON DELETE RESTRICT,
  CONSTRAINT config_plans_applied_fkey FOREIGN KEY (applied_version) REFERENCES config_versions (version) ON DELETE RESTRICT,
  CONSTRAINT config_plans_applied_complete CHECK ((status = 'applied') = (applied_version IS NOT NULL AND applied_at IS NOT NULL))
);

CREATE TABLE active_config_pointer (
  singleton boolean PRIMARY KEY DEFAULT true,
  active_version bigint NOT NULL,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT active_config_pointer_singleton CHECK (singleton = true),
  CONSTRAINT active_config_pointer_version_fkey FOREIGN KEY (active_version) REFERENCES config_versions (version) ON DELETE RESTRICT
);

-- Canonical AAD binding prevents row-swap attacks: "<secret_key>|<key_version>|<master_key_id>".
CREATE TABLE sealed_secrets (
  secret_key text PRIMARY KEY,
  key_version integer NOT NULL,
  master_key_id text NOT NULL,
  cipher_algorithm text NOT NULL,
  wrapped_dek bytea NOT NULL,
  dek_nonce bytea NOT NULL,
  ciphertext bytea NOT NULL,
  value_nonce bytea NOT NULL,
  aad_text text NOT NULL,
  updated_by_kind text NOT NULL,
  updated_by_id text NOT NULL,
  reason text NOT NULL,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT sealed_secrets_key_nonempty CHECK (length(btrim(secret_key)) > 0),
  CONSTRAINT sealed_secrets_master_key_nonempty CHECK (length(btrim(master_key_id)) > 0),
  CONSTRAINT sealed_secrets_reason_nonempty CHECK (length(btrim(reason)) > 0),
  CONSTRAINT sealed_secrets_updated_by_kind_check CHECK (updated_by_kind IN ('learner', 'admin', 'service', 'peer_unix')),
  CONSTRAINT sealed_secrets_version_positive CHECK (key_version > 0),
  CONSTRAINT sealed_secrets_alg_check CHECK (cipher_algorithm = 'XChaCha20-Poly1305'),
  CONSTRAINT sealed_secrets_nonce_len_check CHECK (octet_length(dek_nonce) = 24 AND octet_length(value_nonce) = 24),
  CONSTRAINT sealed_secrets_dek_len_check CHECK (octet_length(wrapped_dek) = 48),
  CONSTRAINT sealed_secrets_ct_len_check CHECK (octet_length(ciphertext) >= 16),
  CONSTRAINT sealed_secrets_aad_check CHECK (aad_text = (secret_key || '|' || key_version::text || '|' || master_key_id))
);

-- Hash-chained append-only monthly RANGE-partitioned audit log inside the isolated `audit` schema.
-- Writers MUST serialize under `pg_advisory_xact_lock(hashtext('cms_control.audit_log.chain'))`
-- so prev_hash -> entry_hash forms one strict total order with zero forks.
-- Operational contract: pre-create monthly partitions at least N+2 months ahead; alert whenever
-- `SELECT count(*) FROM audit.audit_log_default` is greater than zero.
CREATE TABLE audit.audit_log (
  seq bigint GENERATED ALWAYS AS IDENTITY,
  recorded_at timestamptz NOT NULL DEFAULT now(),
  source_service text NOT NULL,
  actor_kind text NOT NULL,
  actor_id text NOT NULL,
  action text NOT NULL,
  target_kind text NOT NULL,
  target_id text NOT NULL,
  outcome text NOT NULL,
  metadata_json jsonb NOT NULL DEFAULT '{}'::jsonb,
  request_id text NOT NULL,
  prev_hash bytea NOT NULL,
  entry_hash bytea NOT NULL,
  CONSTRAINT audit_log_pkey PRIMARY KEY (recorded_at, seq),
  CONSTRAINT audit_log_actor_kind_check CHECK (actor_kind IN ('learner', 'admin', 'service', 'peer_unix')),
  CONSTRAINT audit_log_outcome_check CHECK (outcome IN ('allowed', 'denied', 'succeeded', 'failed')),
  CONSTRAINT audit_log_hash_len_check CHECK (octet_length(prev_hash) = 32 AND octet_length(entry_hash) = 32),
  CONSTRAINT audit_log_source_nonempty CHECK (length(btrim(source_service)) > 0),
  CONSTRAINT audit_log_action_nonempty CHECK (length(btrim(action)) > 0),
  CONSTRAINT audit_log_target_kind_nonempty CHECK (length(btrim(target_kind)) > 0),
  CONSTRAINT audit_log_target_id_nonempty CHECK (length(btrim(target_id)) > 0),
  CONSTRAINT audit_log_request_id_nonempty CHECK (length(btrim(request_id)) > 0),
  CONSTRAINT audit_log_metadata_object CHECK (jsonb_typeof(metadata_json) = 'object')
) PARTITION BY RANGE (recorded_at);

CREATE TABLE audit.audit_log_2026_12 PARTITION OF audit.audit_log
  FOR VALUES FROM ('2026-12-01 00:00:00+00') TO ('2027-01-01 00:00:00+00');

CREATE TABLE audit.audit_log_2027_01 PARTITION OF audit.audit_log
  FOR VALUES FROM ('2027-01-01 00:00:00+00') TO ('2027-02-01 00:00:00+00');

CREATE TABLE audit.audit_log_default PARTITION OF audit.audit_log DEFAULT;

CREATE INDEX audit_log_seq_idx ON audit.audit_log (seq);
CREATE INDEX audit_log_actor_idx ON audit.audit_log (actor_id, recorded_at DESC);
CREATE INDEX audit_log_action_idx ON audit.audit_log (action, recorded_at DESC);

CREATE FUNCTION audit.audit_log_immutable() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, audit
AS $$
BEGIN
  RAISE EXCEPTION 'audit.audit_log is append-only; % on seq % is forbidden', TG_OP, OLD.seq
    USING ERRCODE = 'restrict_violation';
END;
$$;

-- Trigger on partitioned parent propagates to existing and future child partitions (PG 13+).
CREATE TRIGGER audit_log_no_mutation
  BEFORE UPDATE OR DELETE ON audit.audit_log
  FOR EACH ROW EXECUTE FUNCTION audit.audit_log_immutable();

-- Explicit per-object REVOKE + GRANT on parent AND every child partition (parent REVOKE does not
-- cascade in PostgreSQL). Every future monthly partition migration repeats these exact statements.
REVOKE ALL ON audit.audit_log FROM PUBLIC, cms_control_app, cms_control_audit_writer;
REVOKE ALL ON audit.audit_log_2026_12 FROM PUBLIC, cms_control_app, cms_control_audit_writer;
REVOKE ALL ON audit.audit_log_2027_01 FROM PUBLIC, cms_control_app, cms_control_audit_writer;
REVOKE ALL ON audit.audit_log_default FROM PUBLIC, cms_control_app, cms_control_audit_writer;

GRANT SELECT ON audit.audit_log TO cms_control_app;
GRANT SELECT ON audit.audit_log_2026_12 TO cms_control_app;
GRANT SELECT ON audit.audit_log_2027_01 TO cms_control_app;
GRANT SELECT ON audit.audit_log_default TO cms_control_app;

GRANT SELECT, INSERT ON audit.audit_log TO cms_control_audit_writer;
GRANT SELECT, INSERT ON audit.audit_log_2026_12 TO cms_control_audit_writer;
GRANT SELECT, INSERT ON audit.audit_log_2027_01 TO cms_control_audit_writer;
GRANT SELECT, INSERT ON audit.audit_log_default TO cms_control_audit_writer;
GRANT USAGE, SELECT ON SEQUENCE audit.audit_log_seq_seq TO cms_control_audit_writer;

CREATE TABLE audit.audit_checkpoints (
  id uuid PRIMARY KEY,
  from_seq bigint NOT NULL,
  to_seq bigint NOT NULL,
  tip_hash bytea NOT NULL,
  ed25519_signature bytea NOT NULL,
  signing_key_id text NOT NULL,
  offsite_object_key text,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT audit_checkpoints_range_check CHECK (from_seq > 0 AND to_seq >= from_seq),
  CONSTRAINT audit_checkpoints_to_seq_unique UNIQUE (to_seq),
  CONSTRAINT audit_checkpoints_hash_len_check CHECK (octet_length(tip_hash) = 32),
  CONSTRAINT audit_checkpoints_sig_len_check CHECK (octet_length(ed25519_signature) = 64)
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

-- Explicit least-privilege grants for cms_control_app (zero DELETE on immutable tables).
GRANT SELECT, INSERT ON config_versions TO cms_control_app;
GRANT SELECT, INSERT, UPDATE ON config_plans TO cms_control_app;
GRANT SELECT, INSERT, UPDATE ON active_config_pointer TO cms_control_app;
GRANT SELECT, INSERT, UPDATE ON sealed_secrets TO cms_control_app;
GRANT SELECT, INSERT ON audit.audit_checkpoints TO cms_control_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_control_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_control_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TABLE audit.audit_checkpoints;
DROP TRIGGER audit_log_no_mutation ON audit.audit_log;
DROP FUNCTION audit.audit_log_immutable();
DROP TABLE audit.audit_log;
DROP TABLE sealed_secrets;
DROP TABLE active_config_pointer;
DROP TABLE config_plans;
DROP TABLE config_versions;
