import type { Gate } from "../contract.ts";

/// The content-database gate seeds the shipped bank into a scratch cluster and proves a second seed writes nothing;
/// the check carries that falsification, so the runner gate runs it with the build it needs.
export const CONTENT_DB_GATE: Gate = {
  id: "content-db",
  needs: ["build/safety/services/bank/cms_seed_content"],
  stage: ["services/bank/legacy", "content", "deploy", "docs/dependencies.md", "tools"],
  command: {
    command: "bash",
    args: ["tools/check-content-db.sh", "{repo}/build/safety/services/bank/cms_seed_content"],
  },
  cases: [
    {
      name: "the import is idempotent",
      expect: { status: "zero" },
    },
  ],
};
