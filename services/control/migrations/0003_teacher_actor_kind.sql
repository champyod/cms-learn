-- migrate:up
-- Actor assertions can carry the human teacher actor kind; widen the persisted actor-kind
-- constraints so teacher-attributed config, secret, and audit rows remain representable.
ALTER TABLE config_versions DROP CONSTRAINT config_versions_actor_kind_check;
ALTER TABLE config_versions ADD CONSTRAINT config_versions_actor_kind_check
  CHECK (applied_by_kind IN ('learner', 'admin', 'service', 'peer_unix', 'teacher'));

ALTER TABLE sealed_secrets DROP CONSTRAINT sealed_secrets_updated_by_kind_check;
ALTER TABLE sealed_secrets ADD CONSTRAINT sealed_secrets_updated_by_kind_check
  CHECK (updated_by_kind IN ('learner', 'admin', 'service', 'peer_unix', 'teacher'));

ALTER TABLE audit.audit_log DROP CONSTRAINT audit_log_actor_kind_check;
ALTER TABLE audit.audit_log ADD CONSTRAINT audit_log_actor_kind_check
  CHECK (actor_kind IN ('learner', 'admin', 'service', 'peer_unix', 'teacher'));

-- migrate:down
ALTER TABLE audit.audit_log DROP CONSTRAINT audit_log_actor_kind_check;
ALTER TABLE audit.audit_log ADD CONSTRAINT audit_log_actor_kind_check
  CHECK (actor_kind IN ('learner', 'admin', 'service', 'peer_unix'));

ALTER TABLE sealed_secrets DROP CONSTRAINT sealed_secrets_updated_by_kind_check;
ALTER TABLE sealed_secrets ADD CONSTRAINT sealed_secrets_updated_by_kind_check
  CHECK (updated_by_kind IN ('learner', 'admin', 'service', 'peer_unix'));

ALTER TABLE config_versions DROP CONSTRAINT config_versions_actor_kind_check;
ALTER TABLE config_versions ADD CONSTRAINT config_versions_actor_kind_check
  CHECK (applied_by_kind IN ('learner', 'admin', 'service', 'peer_unix'));
