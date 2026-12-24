-- migrate:up
-- AppendAuditEntry persists its idempotency response in the same transaction as the audit insert,
-- so the dedicated audit writer role needs access to idempotency_keys and the public schema.
GRANT USAGE ON SCHEMA public TO cms_control_audit_writer;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_control_audit_writer;

-- migrate:down
REVOKE SELECT, INSERT, DELETE ON idempotency_keys FROM cms_control_audit_writer;
REVOKE USAGE ON SCHEMA public FROM cms_control_audit_writer;
