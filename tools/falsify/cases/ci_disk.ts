import type { Gate } from "../contract.ts";

/// The runner-disk gate: the workflow's disk measurement, floor and bounded cleanup, proven removable —
/// each plant deletes one of them and the checker must name it.
export const CI_DISK_GATE: Gate = {
  id: "ci-disk",
  stage: [".github/workflows/ci.yml", ".github/workflows/nightly.yml"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-ci-disk.ts", "--root", "{root}"],
  },
  cases: [
    {
      name: "the shipped workflow's disk steps",
      expect: { status: "zero" },
    },
    {
      name: "a floor that is not asserted",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "          floor_gib=10\n",
          replace: "          disk_target=10\n",
        },
      ],
      expect: { status: "non-zero", message: "floor" },
    },
    {
      name: "the floor is not overridable",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "          if [ -n \"${CMSLEARN_RUNNER_FLOOR_GIB:-}\" ]; then\n",
          replace: "          if [ -n \"${RUNNER_DISK_FLOOR_GIB:-}\" ]; then\n",
        },
      ],
      expect: { status: "non-zero", message: "CMSLEARN_RUNNER_FLOOR_GIB" },
    },
    {
      name: "the default floor is gone",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "            floor_gib=10\n",
          replace: "            floor_gib=\"\"\n",
        },
      ],
      expect: { status: "non-zero", message: "default" },
    },
    {
      name: "the after-the-job free-space reading",
      plant: [
        {
          kind: "patch",
          path: ".github/workflows/ci.yml",
          find: "          df -h /\n          if [ -f \"$RUNNER_TEMP/disk-before-gib\" ]; then\n",
          replace: "          if [ -f \"$RUNNER_TEMP/disk-before-gib\" ]; then\n",
        },
      ],
      expect: { status: "non-zero", message: "free-space" },
    },
  ],
};
