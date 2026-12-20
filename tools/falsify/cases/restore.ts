import type { Gate } from "../contract.ts";

/// The restore gate: the operator's drill restores an encrypted archive into a scratch database and the gate
/// asserts the rows, the dropped scratch database and the untouched live database. Its account is the
/// deployment environment the drill documents; the gate refuses by name when a piece of it is absent.
export const RESTORE_GATE: Gate = {
  id: "restore",
  stage: ["deploy", "tools"],
  requires: [
    {
      command: "age",
      provide: "install the age package — the drill decrypts the archive with it and age-keygen writes the key",
    },
    {
      command: "pg_restore",
      provide: "install the PostgreSQL client tools (pg_dump, pg_restore, psql)",
    },
    {
      command: "pg_dump",
      provide: "install the PostgreSQL client tools (pg_dump, pg_restore, psql)",
    },
    {
      command: "psql",
      provide: "install the PostgreSQL client tools (pg_dump, pg_restore, psql)",
    },
  ],
  command: { command: "bash", args: ["tools/check-restore.sh"] },
  cases: [
    {
      name: "the operator's drill restores rows",
      expect: { status: "zero" },
    },
    {
      name: "a scratch name that equals the live name",
      command: {
        command: "bash",
        args: ["tools/check-restore.sh"],
        env: {
          DATABASE_URL: "postgres://probe@127.0.0.1:5432/cmslearn_probe",
          SCRATCH_DB: "cmslearn_probe",
        },
      },
      expect: { status: "non-zero", message: "equals the live database name" },
    },
    {
      // A closed learner's email survived in the archive: the promise to guardians is that it does not, so
      // the drill must refuse the archive instead of passing it. The plant makes the restored-database count
      // report one surviving address, and the gate's own assertion is then what has to catch it.
      name: "a closed account still holds an email in the archive",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/restore-drill.sh",
          find: 'log "closed accounts with an email: ${closed_with_email}"\n',
          replace: 'log "closed accounts with an email: 1"\n',
        },
      ],
      expect: { status: "non-zero", message: "closed account(s) still hold an email" },
    },
    {
      // A closed learner's submission survived in the archive: ADR 0074 says the programs are deleted with the
      // account, so the drill must refuse the archive when the count is not zero.
      name: "a closed account's submission survives in the archive",
      plant: [
        {
          kind: "patch",
          path: "deploy/backup/restore-drill.sh",
          find: 'log "submissions of closed accounts: ${closed_with_submissions}"\n',
          replace: 'log "submissions of closed accounts: 1"\n',
        },
      ],
      expect: { status: "non-zero", message: "survive in the restored archive" },
    },
  ],
};
