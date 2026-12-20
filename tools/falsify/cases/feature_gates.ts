import type { Gate } from "../contract.ts";

/// The feature-gates gate: every shipped row in the shipped FEATURES.md names a gate or gives the reason none
/// covers it; a planted row that does neither is refused by its id.
export const FEATURE_GATES_GATE: Gate = {
  id: "feature-gates",
  stage: ["FEATURES.md", "package.json"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-feature-gates.ts", "--root", "{repo}", "--features", "{root}/FEATURES.md"],
  },
  cases: [
    {
      name: "the shipped registry",
      expect: { status: "zero" },
    },
    {
      name: "a shipped row with no gate and no reason",
      plant: [
        {
          kind: "patch",
          path: "FEATURES.md",
          find: "| F-076 |",
          replace: "| F-999 | a planted open feature | C | ● | `content/topics.json` |\n| F-076 |",
        },
      ],
      expect: { status: "non-zero", message: "F-999" },
    },
  ],
};
