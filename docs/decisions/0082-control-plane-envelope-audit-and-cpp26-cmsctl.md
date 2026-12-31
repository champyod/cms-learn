# 0082 Control plane envelope encryption, hash-chained audit, and C++26 `cmsctl`

Status: accepted · partially superseded by 0090

## Context

Mutable runtime configuration, secret storage, and audit logging require verifiable integrity and
clean rollback without granting operators direct shell access to modify database rows. Audit logs
must resist silent tampering even if the application role is compromised, and local CLI commands must
never trust client-asserted operator identities.

## Decision

Implement `control` (`cms_control`) and the C++26 `cmsctl` CLI with the following guarantees:

- **Plan -> Diff -> Apply -> Rollback**: Desired configuration is schema-validated, diffed against
  the active snapshot, digested with SHA-256, committed atomically into `config_versions` and
  `active_config_pointer`, and broadcast over `CMS_CONTROL_EVENTS` (`cms.control.snapshot.updated`,
  `allow_rollup_hdrs: false`, per-instance durable `service-config-watcher-<svc>-<instance>`).
- **Envelope Encryption**: Secrets in `sealed_secrets` use `libsodium` `XChaCha20-Poly1305` envelope
  encryption (48B wrapped DEK under a host master seal key, 24B nonces, dual-key rotation via
  `RotateSealKey`, canonical AAD `<secret_key>|<key_version>|<master_key_id>` to stop row-swap
  attacks).
- **Tamper-Evident Audit Log (`audit` schema)**: `audit.audit_log` and its monthly `RANGE`
  partitions live inside an isolated `audit` schema with zero default grants to `cms_control_app`.
  Explicit `REVOKE ALL` and per-partition grants restrict `cms_control_app` to `SELECT` and
  `cms_control_audit_writer` to `SELECT, INSERT` only. A `BEFORE UPDATE OR DELETE` trigger blocks
  mutations on parent and child partitions. Writers serialize under
  `pg_advisory_xact_lock(hashtext('cms_control.audit_log.chain'))` and bind `source_service` to the
  verified mTLS peer SAN. Monthly partitions are pre-created at least N+2 months ahead, and any row
  landing in `audit.audit_log_default` triggers an operator alert. Periodic `Ed25519`-signed
  checkpoints (`audit.audit_checkpoints`, unique `to_seq`) are archived offsite.
- **C++26 `cmsctl` over UDS**: Retires Rust `cmsctl`. Communicates exclusively over Unix domain
  socket `/run/cmslearn/admin.sock` (directory `0750`, socket `0660`, `root:cmslearn-ops`,
  `proto/cms/v1/admin_uds.proto`, including `DiffConfig`). The server derives `PeerIdentity` from
  Linux kernel `SO_PEERCRED` (`uid`/`gid`/`pid`) against a fail-closed `uid`/`gid` allowlist and
  never trusts client fields.

```mermaid
sequenceDiagram
  autonumber
  participant CLI as cmsctl (C++26)
  participant Ctrl as control
  participant Writer as cms_control_audit_writer
  participant PG as cms_control PG

  CLI->>Ctrl: gRPC PlanConfig / ApplyConfig over /run/cmslearn/admin.sock
  Ctrl->>Ctrl: Kernel SO_PEERCRED -> fail-closed uid/gid allowlist
  Ctrl->>PG: Plan / Diff / Apply config_versions
  Ctrl->>Writer: Append audit record (advisory lock serialized)
  Writer->>PG: INSERT audit.audit_log partition (prev_hash -> entry_hash)
  Ctrl->>PG: Periodic CreateAuditCheckpoint (Ed25519 signature)
```

## Rejected Alternatives

- **Direct `UPDATE`/`DELETE` permissions on `audit_log` or blanket default grants**: lets a
  compromised app process rewrite history on child partitions undetected.
- **Single TCP admin port with bearer token**: unnecessarily exposes operator actions to the network
  when the socket lives on the operator host.
- **Store secrets directly in `.env` files with no rotation API**: lacks audit history, schema
  validation, and zero-downtime dual-key rewrapping.

## Flip Conditions

- Regulatory requirements mandate hardware HSM key wrapping or external immutable WORM audit storage
  for real-time replication beyond periodic offsite signed checkpoints.

## Consequences

- Every configuration change is diffable, auditable, and reversible in one transaction.
- Deleting or editing an `audit.audit_log` row is blocked by both schema grants and triggers and
  would break SHA-256 chain verification and signed checkpoints.
