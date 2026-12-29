import type { Gate } from "../contract.ts";

/// The query-plan gate proves the unseen-task query uses progress's index and falls back to a sequential scan
/// when the index is dropped; the check carries that falsification, so the runner gate runs it with the build it needs.
export const UNSEEN_GATE: Gate = {
  id: "unseen",
  needs: ["build/safety/services/bank/cms_seed_content"],
  stage: ["services/bank/legacy", "content", "deploy", "docs/dependencies.md", "tools"],
  command: {
    command: "bash",
    args: ["tools/check-unseen.sh", "{repo}/build/safety/services/bank/cms_seed_content"],
  },
  cases: [
    {
      name: "the query plan uses the index and needs it",
      expect: { status: "zero" },
    },
  ],
};
