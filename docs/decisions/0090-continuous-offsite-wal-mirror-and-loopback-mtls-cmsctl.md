# 0090 Continuous offsite WAL mirror, split seal keys, and loopback mTLS `cmsctl`

Status: accepted · Supersedes: ADR 0082, ADR 0085

(Partially supersedes ADR 0082 UDS operator transport and shared seal/checkpoint key co-location, and ADR 0085 local-Garage WAL-G archiving order.)

## Context

In `deploy/docker-compose.yml`, both `database` and `backup` set `WALG_S3_PREFIX` to on-host `http://garage:3900`, and `deploy/backup/run.sh` runs daily offsite `restic` **before** `wal-g-basebackup`. Total server loss at `02:25Z` therefore loses up to 23h 55m of committed data (violating the `RPO <= 5 min` target by ~287x) and breaks `deploy/backup/restore-drill.sh` (which expects offsite WAL-G before Garage restore). A local Garage outage also stalls `archive_command` and grows `pg_wal`.

On the operator control plane, `auth` and `control` share the same `seal_master_key`, `control` co-locates `cms_control_audit_writer` with `audit_checkpoint_signing_key`, and `/run/cmslearn/admin.sock` sits on a container-private `tmpfs` (`mode=1777`) unreachable from the host without `docker exec -u 0`. Even if bind-mounted, `uds_server.cpp` calls `chmod` on a host-owned parent directory and authorizes full rotate capabilities on `uid_ok || gid_ok`.

## Decision

1. **Air-gapped PostgreSQL + continuous offsite WAL mirror (`RPO <= 5 min`)**:
   - `database` stays strictly on `data-net` (zero egress) and archives `WAL-G` segments to a dedicated local WAL spool volume (decoupling `archive_command` from Garage and ISP blips).
   - `backup` (already holding `egress`) mirrors new WAL-G segments offsite every 1–5 minutes and runs `restic` Garage backups every 15–30 minutes (or S3 replication), matching `deploy/backup/restore-drill.sh`'s offsite-first recovery order.
   - Provision/unify Garage buckets (`cms-learn` and `submissions`) declaratively in `stack-init` (ADR 0091).
2. **Loopback mTLS `cmsctl` replacing container-trapped UDS**:
   - Bind `AdminUdsService` (evolving as the operator RPC surface in `proto/cms/v1/admin_uds.proto`) on `127.0.0.1:8444` over `step-ca` mTLS with short-lived per-operator client certificates (`cms-ops-<name>`).
   - Enforce distinct SAN/role profiles (`ops-ro` read-only vs `ops-admin` apply/rotate/checkpoint) and eliminate host/container UID/GID bind-mount hacks and `docker exec -u 0`.
3. **Key and audit-signer separation**:
   - Split `auth_seal_master_key` and `control_seal_master_key` into distinct secret files.
   - Isolate `audit_checkpoint_signing_key` from `control` via a dedicated checkpoint signer or offsite WORM S3 Object Lock anchor so a compromised `control` cannot forge checkpoints over rewritten audit rows.

## Chosen Flow

```mermaid
sequenceDiagram
  autonumber
  box Operator & Control
    participant Ops as Operator (cmsctl)
    participant Ctrl as cms-control (127.0.0.1:8444 mTLS)
  end
  box Air-Gapped Data Zone
    participant PG as Postgres (zero egress)
    participant Spool as Local WAL Spool + Garage
  end
  box Offsite DR Zone
    participant Bkp as backup Sidecar (egress)
    participant Off as Offsite S3 / WORM
  end

  PG->>Spool: wal-g wal-push -> local spool (immune to Garage/ISP blips)
  Bkp->>Off: Mirror new WAL segments every 1-5 min + Garage restic every 15-30 min
  Ops->>Ctrl: cmsctl over 127.0.0.1:8444 mTLS (cms-ops-<name> short-lived cert)
  Ctrl-->>Off: Isolated checkpoint signer anchors audit checkpoint to WORM bucket
```

## Rejected Options

- **Option B — Continuous WAL mirror + fixed host bind-mount UDS (`SO_PEERCRED`)**: keeps UDS model, rejected due to fragile host directory/GID alignment with container `10001:10001` and UID-only operator attribution.
- **Option C — Direct Postgres offsite WAL-G via HTTPS allowlist proxy + host bind-mount UDS**: simpler sync path, rejected because it punches an egress path out of Postgres and lets ISP outages stall `pg_wal`.

## Flip Conditions

- Flips to host bind-mount UDS (`uid && gid`, separate RO/admin groups) if operators require zero certificate issuance on local SSH shells and accept managing host `/run/cmslearn-ops` group permissions.
- Flips to direct Postgres allowlist proxy only if maintaining a local WAL spool sync loop proves operationally undesirable and Postgres egress is explicitly permitted.
