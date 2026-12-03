import type { Gate } from "../contract.ts";

/// The gate-reach gate: the shipped manifest passes, and a script no tier reaches is named. The plant adds
/// an orphan instead of removing a tier line, so the case proves the check catches a gate nobody wired in.
export const GATE_REACH_GATE: Gate = {
  id: "gate-reach",
  stage: ["package.json"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-gate-reach.ts", "--root", "{repo}", "--package", "{root}/package.json"],
  },
  cases: [
    {
      name: "the shipped manifest",
      expect: { status: "zero" },
    },
    {
      name: "a script no tier reaches",
      plant: [
        {
          kind: "patch",
          path: "package.json",
          find: '"check:registry:falsify": "bun run tools/falsify/runner.ts registry",',
          replace:
            '"check:registry:falsify": "bun run tools/falsify/runner.ts registry",\n    "check:orphan-gate": "bash tools/check-orphan-gate.sh",',
        },
      ],
      expect: { status: "non-zero", message: "check:orphan-gate" },
    },
  ],
};
