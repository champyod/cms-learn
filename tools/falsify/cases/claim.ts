import type { Gate } from "../contract.ts";

/// The claim gate: a claim is exclusive, an empty queue hands out nothing, and a claim older than the lease
/// comes back. The statement under test is extracted from judge/src/worker.cpp rather than copied here, so the
/// two plants below break the lease clause in that file and the gate reports what stopped holding.
export const CLAIM_GATE: Gate = {
  id: "claim",
  stage: ["deploy", "docs/dependencies.md", "judge", "tools"],
  requires: [
    {
      command: "initdb",
      provide:
        "install PostgreSQL (initdb, pg_ctl, psql) on PATH — the claim gate starts its own scratch cluster and sets the PG* connection apply-plan.sh and the seeder read (PGHOST, PGPORT, PGDATABASE, PGUSER)",
    },
    {
      command: "pg_ctl",
      provide:
        "install PostgreSQL (initdb, pg_ctl, psql) on PATH — the claim gate starts its own scratch cluster and sets the PG* connection apply-plan.sh and the seeder read (PGHOST, PGPORT, PGDATABASE, PGUSER)",
    },
    {
      command: "psql",
      provide:
        "install PostgreSQL (initdb, pg_ctl, psql) on PATH — the claim gate starts its own scratch cluster and sets the PG* connection apply-plan.sh and the seeder read (PGHOST, PGPORT, PGDATABASE, PGUSER)",
    },
    {
      command: "pgschema",
      provide: "install pgschema 1.13.4 and put it on PATH — apply-plan.sh renders the plan with it",
    },
  ],
  command: { command: "bash", args: ["tools/check-claim.sh"] },
  cases: [
    {
      name: "the shipped claim statement",
      expect: { status: "zero" },
    },
    {
      name: "lease-ignored",
      plant: [
        {
          kind: "patch",
          path: "judge/src/worker.cpp",
          find: "(claimed_at IS NULL OR claimed_at < now() - make_interval(mins => $2::int))",
          replace: "claimed_at IS NULL",
        },
      ],
      expect: { status: "non-zero", message: "claimable again" },
    },
    {
      name: "lease-zero",
      plant: [
        {
          kind: "patch",
          path: "judge/src/worker.cpp",
          find: "claimed_at < now() - make_interval(mins => $2::int)",
          replace: "claimed_at < now()",
        },
      ],
      expect: { status: "non-zero", message: "takes none" },
    },
  ],
};
