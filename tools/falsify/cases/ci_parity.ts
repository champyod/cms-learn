import type { Gate } from "../contract.ts";

/// The CI-parity gate: the workflow's fast-lane commands match the fast tier's steps, and a divergence —
/// an extra argument, or a command the tier does not declare — is refused by name.
export const CI_PARITY_GATE: Gate = {
  id: "ci-parity",
  stage: ["tools/gate-fast.sh", "tools/gate-all.sh", ".github/workflows/ci.yml", ".github/workflows/nightly.yml"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-ci-parity.ts", "--root", "{root}"],
  },
  cases: [
    {
      name: "the shipped workflow and tier",
      expect: { status: "zero" },
    },
    {
      name: "a whole-tier stage nothing reaches",
      plant: [
        {
          kind: "patch",
          path: "tools/gate-all.sh",
          find: "  \"gate|gate|\"\n",
          replace: "  \"gate|gate|\"\n  \"check:planted-stage|check:planted-stage|\"\n",
        },
      ],
      expect: { status: "non-zero", message: "check:planted-stage" },
    },
    {
      name: "a step run with an argument the tier does not declare",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "        run: bun run check:pm\n",
          replace: "        run: bun run check:pm --strict\n",
        },
      ],
      expect: { status: "non-zero", message: "check:pm" },
    },
    {
      name: "a command the fast tier does not declare",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "        run: bun run check:catalogue\n",
          replace: "        run: bun run check:categories\n",
        },
      ],
      expect: { status: "non-zero", message: "check:categories" },
    },
  ],
};
