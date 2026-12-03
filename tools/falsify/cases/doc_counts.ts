import type { Gate } from "../contract.ts";

/// The doc-counts gate: the shipped plan's quoted registry counts match FEATURES.md, and a count the
/// registry no longer prints is refused by the plan line that quotes it.
export const DOC_COUNTS_GATE: Gate = {
  id: "doc-counts",
  stage: ["docs/plan.md"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-doc-counts.ts", "--root", "{repo}", "--plan", "{root}/docs/plan.md"],
  },
  cases: [
    {
      name: "the shipped plan",
      expect: { status: "zero" },
    },
    {
      name: "a count the registry no longer prints",
      plant: [
        {
          kind: "patch",
          path: "docs/plan.md",
          find: "59 shipped, 3 partial,",
          replace: "54 shipped, 6 partial,",
        },
      ],
      expect: { status: "non-zero", message: "check:registry" },
    },
  ],
};
