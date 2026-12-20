# 0074 Close deletes a learner's submissions and the archives are rewritten the same way

Status: accepted 2026-12-19 · decision by the operator

## What was chosen

Closing a learner account is the erasure ADR 0064 promises, so `close_account` deletes that learner's
`submissions` rows after writing the tombstone; `submission_comparisons` cascades from the submission
foreign key. Progress rows, the tombstoned account row, audit events and sessions stay, because they
carry no program text and the audit trail must keep naming what happened. Every archive in
`BACKUP_DIR` is rewritten by `deploy/backup/redact-archives.sh`, which now deletes those submissions
as well as blanking the closed accounts' identifying columns. `deploy/backup/restore-drill.sh` counts
`submissions of closed accounts`, fails on a non-zero count, and `tools/check-restore.sh` refuses a
drill that does not log the count or reports it non-zero; `tools/falsify/cases/restore.ts` plants a
surviving submission and requires the gate to go red. The operator copies a rewritten archive back
over the provider-side offsite copy; the local gate cannot reach that copy.

## Why

ADR 0064 fixes retention at the account's lifetime and makes closing the erasure; a logical delete is
the smallest mechanism that keeps that promise: the foreign key already cascades, the backup drill
already rewrites archives, and adding the count to the drill makes resurrection on restore a gate
failure rather than a silent loss. The object store holds no learner object, so no store deletion path
is needed.

## Options considered and rejected

- **Blank the source text, keep the rows** — keeps more history, but leaves the plaintext candidate in
  old row versions and WAL until vacuum and weakens the "deleted with it" sentence.
- **Per-learner key crypto-shredding** — works across immutable copies only when keys live outside the
  database and every archive (NIST SP 800-88r2/ISO 27040) and all key copies are zeroized; this
  deployment has no external key service, and its archives are already rewritten, so the extra key
  custody risk buys nothing here.
- **Store only a hash and the verdict from write** — maximal minimisation but removes source display,
  re-judge and code comparisons from the product.
- **Partition or per-learner store drop** — physical drop, but one partition per learner is not a
  workable production granularity.
- **Amend ADR 0064 to retain code** — honest only by weakening the guardian notice.

## What this changes

- `api/src/admin_actions.cpp` (`close_account` deletes the learner's submissions),
  `api/tests/admin_actions_lifecycle_test.cpp` (expects zero submissions after close),
  `deploy/backup/redact-archives.sh`, `deploy/backup/restore-drill.sh`, `tools/check-restore.sh`,
  `tools/falsify/cases/restore.ts`.

## What is not built

An automatic copy-back to a provider-side offsite archive; the runbook step replaces the local archive
and the operator copies it back. The live database's dead tuples and WAL age out with vacuum and
rotation, which is logical erasure rather than a disk wipe.
