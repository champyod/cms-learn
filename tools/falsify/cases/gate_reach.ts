import type { Gate } from "../contract.ts";

/// The gate-reach gate: the shipped manifest passes, and a script no tier reaches is named. The plant adds
/// an orphan instead of removing a tier line, so the case proves the check catches a gate nobody wired in.
export const GATE_REACH_GATE: Gate = {
  id: "gate-reach",
  stage: ["package.json", "tools", ".github"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-gate-reach.ts", "--root", "{root}", "--package", "{root}/package.json"],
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
    {
      name: "a shell script nothing invokes and no reason given",
      plant: [
        {
          kind: "write",
          path: "tools/check-orphan-probe.sh",
          content: "#!/usr/bin/env bash\nexit 0\n",
        },
      ],
      expect: { status: "non-zero", message: "check-orphan-probe.sh" },
    },
    {
      name: "a case file no script runs",
      plant: [
        {
          kind: "write",
          path: "tools/falsify/cases/orphan_probe.ts",
          content:
            'import type { Gate } from "../contract.ts";\n\nexport const ORPHAN_CASE_GATE: Gate = {\n  id: "orphan-case-probe",\n  stage: [],\n  command: { command: "bash", args: ["-c", "exit 1"] },\n  cases: [{ name: "control", expect: { status: "zero" } }],\n};\n',
        },
      ],
      expect: { status: "non-zero", message: "orphan-case-probe" },
    },
  ],
};
