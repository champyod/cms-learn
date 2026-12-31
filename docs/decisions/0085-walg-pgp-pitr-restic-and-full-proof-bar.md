# 0085 `WAL-G` PGP PITR, `restic` Garage backups, and full proof bar

Status: accepted · partially superseded by 0090

## Context

Nightly logical dumps lose up to 24 hours of submissions, ratings, and audit history on disk failure.
Backups stored in external object storage also expose student data if encrypted with a key residing on
the same compromised server. Finally, green unit tests alone do not prove that security boundaries,
migrations, telemetry profiles, and restore drills actually catch regressions.

## Decision

Mandate continuous encrypted backups, explicit key custody, and a full end-to-end proof bar:

- **PostgreSQL PITR (`WAL-G`)**: Continuous WAL archiving (`archive_timeout = 300s`, RPO <= 5 min,
  RTO <= 30 min) and daily base backups encrypted with an **offline-private-key PGP public key**
  (the production/backup host holds only the public key). Retention: 30 days PITR / 90 days monthly
  archives.
- **Object Store Backups (`restic`)**: Daily encrypted `restic` snapshots of Garage S3 immutable
  buckets sent to an offsite target distinct from the backed-up Garage cluster. The production backup
  container holds the `restic` repository password in a 0600 secret file because `restic` performs
  client-side encryption on upload; the offsite object-storage credential it uses is append-only (no
  delete or prune), while retention/prune and restore run only on the isolated offline host with
  separate admin credentials. A compromised backup host can read the backups it uploaded; the delete
  boundary rests on the append-only credential.
- **PG + Garage Consistency Ordering**: Snapshot Garage S3 **before** (or continuously ahead of)
  PostgreSQL base backup completion so restored database rows never reference missing SHA-256 blobs.
- **Weekly Restore Drill (Key-Custody Reconciliation)**: The weekly restore drill runs on an
  **isolated scratch verifier host** triggered under an operator-unlocked offline key gate (never
  storing the PGP private key on the production or backup-upload host). It verifies all 6 logical
  databases, `audit.audit_log` hash-chain integrity, zero resurrected closed-account submissions, and
  Garage SHA-256 object consistency.
- **Full Proof Bar**: Changes are not verified until the relevant subset (and full suite before
  release) passes:
  1. C++26 `-Werror` compilation, ASan + UBSan test runs, and `clang-tidy`
  2. CycloneDX/SPDX SBOM generation and digest/signature pinning for base images, judge toolchains,
     MIT `tree-sitter` grammars, `dbmate`, `squawk`, `WAL-G`, and `restic`
  3. Live 6-DB / mTLS / NATS / Valkey / Garage end-to-end suite
  4. 5-language `nsjail` + Kafel `seccomp-BPF` security matrix
  5. Falsification harnesses proving every gate catches its planted defect
  6. Both `obs-lean` and `obs-apm` deploy contract checks (including empty/unknown/both guard)
  7. `WAL-G` PGP PITR restore drill
  8. Trivy CVE and secret scan
  9. Repeatable `k6` (**AGPL-3.0**, unmodified CLI) load/soak benchmarks: read p95 <= 50 ms /
     p99 <= 120 ms, submit ACK p99 <= 250 ms, error rate < 0.1% at 100 VUs for 30 min

## Rejected Alternatives

- **Nightly `pg_dump` only**: unacceptable RPO for active classrooms and Olympiad timers.
- **Unattended PGP private key stored on the backup host**: defeats asymmetric encryption if the
  host is compromised.
- **Back up Garage S3 to the same Garage cluster**: single storage failure destroys both live and
  archived copies.

## Flip Conditions

- Managed database infrastructure provides certified continuous PITR with customer-held KMS keys and
  automated restore verification.

## Consequences

- Compromising the production host does not grant delete access to archived backups, and never reveals
  the PostgreSQL PGP private key or the operator-unlocked restore material. It can read the `restic`
  archives it uploaded (client-side encryption key lives on the backup host); that residual is bounded
  by append-only offsite credentials and offline prune/restore.
- Every gate, restore path, and p99 target stays continuously falsified and measured.
