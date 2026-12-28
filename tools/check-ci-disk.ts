#!/usr/bin/env bun
// The runner-disk gate: the workflow measures free space before and after the heavy job, asserts a floor
// before the build, and cleans only what it should. The workflow cannot run from this tree, so the one
// thing that stays checkable is its text: this reads .github/workflows/ci.yml and fails by name when the
// measurement, the floor or the bounded cleanup is gone — a removed step then costs a red gate, not a
// silently rediscovered full disk.
//
// Usage: bun run tools/check-ci-disk.ts [--root DIR]
import { readFileSync } from "node:fs";
import { join } from "node:path";

const WORKFLOWS = [
  { file: ".github/workflows/ci.yml", heavyMarker: "fast tier (every push)" },
  { file: ".github/workflows/nightly.yml", heavyMarker: "full tier — build, run and analyse" },
] as const;
const FLOOR = /floor_gib=([0-9]+)/;
const STEP_NAME = "- name: runner disk — before the heavy step";
const OVERRIDE = "${CMSLEARN_RUNNER_FLOOR_GIB:-}";
const SOURCE_PRINT = "floor_source";
const SHORTFALL = "short by";
const PRUNE_IMAGES = "docker image prune";
const PRUNE_CONTAINERS = "docker container prune";
const CACHE_REASON = "vcpkg archive cache stays";

function main(argv: readonly string[]): number {
  let root = process.cwd();
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    }
  }
  const problems: string[] = [];
  let totalMeasurements = 0;
  let lastFloor = "?";

  for (const { file, heavyMarker } of WORKFLOWS) {
    const path = join(root, file);
    let text: string;
    try {
      text = readFileSync(path, "utf8");
    } catch {
      console.error(`ci-disk FAILED: no workflow at ${path}`);
      return 2;
    }
    const stepStart = text.indexOf(STEP_NAME);
    const stepEnd = stepStart < 0 ? -1 : text.indexOf("\n      - name:", stepStart + STEP_NAME.length);
    const step = stepStart < 0 ? "" : text.slice(stepStart, stepEnd < 0 ? text.length : stepEnd);
    const measurements = (text.match(/df -h/g) ?? []).length;
    totalMeasurements += measurements;
    const floor = FLOOR.exec(step);
    if (floor !== null) {
      lastFloor = floor[1] ?? "?";
    }
    const heavy = text.indexOf(heavyMarker);
    const floorIndex = floor === null ? -1 : stepStart + step.indexOf(floor[0]);
    const afterMeasurement = text.lastIndexOf("df -h");

    if (measurements === 0) {
      problems.push(`${file}: the workflow has no disk step that reports free space — add a step that prints \`df -h\` before the build`);
    } else if (measurements < 2) {
      problems.push(`${file}: the workflow reports free space in only one place — the measurement must run before the build and once more after the job`);
    }
    if (stepStart < 0) {
      problems.push(`${file}: the workflow has no disk step named 'runner disk — before the heavy step'`);
    } else if (floor === null) {
      if (step.includes("CMSLEARN_RUNNER_FLOOR_GIB")) {
        problems.push(`${file}: the floor default is gone — ten GiB must stay the default when CMSLEARN_RUNNER_FLOOR_GIB is unset (\`floor_gib=10\`)`);
      } else {
        problems.push(`${file}: the workflow asserts no disk floor — the step before the build must set \`floor_gib=<GiB>\` and compare free space against it`);
      }
    } else if (floorIndex < 0 || (heavy >= 0 && floorIndex > heavy)) {
      problems.push(`${file}: the floor is not checked before the heavy step — it must run before \`${heavyMarker}\``);
    }
    if (heavy >= 0 && afterMeasurement < heavy) {
      problems.push(`${file}: the after-the-job free-space reading is missing — the last reading must come after the heavy steps`);
    }
    if (!text.includes(SHORTFALL)) {
      problems.push(`${file}: the floor failure names no shortfall — it must print how many GiB are missing, not just that a floor was missed`);
    }
    if (!text.includes(PRUNE_IMAGES) || !text.includes(PRUNE_CONTAINERS)) {
      problems.push(`${file}: the bounded cleanup is missing — \`docker image prune\` and \`docker container prune\` must remove dangling images and stopped containers`);
    }
    if (stepStart >= 0 && !step.includes(OVERRIDE)) {
      problems.push(`${file}: the floor is not adjustable — read it from \${CMSLEARN_RUNNER_FLOOR_GIB:-} with 10 GiB as the default, so a repository administrator can change the policy without editing the workflow body`);
    }
    if (stepStart >= 0 && !step.includes(SOURCE_PRINT)) {
      problems.push(`${file}: the step does not print which floor applied and where it came from — it must print the value and whether it is the default or the environment`);
    }
    if (!text.includes(CACHE_REASON)) {
      problems.push(`${file}: the step does not say why the vcpkg archive cache is kept — deleting it turns the next run into a from-source build of every port, and that reason must sit in the step's own comment`);
    }
  }

  if (problems.length > 0) {
    console.error("ci-disk FAILED");
    for (const problem of problems) {
      console.error(`  ${problem}`);
    }
    return 1;
  }
  console.log(
    `  ${totalMeasurements} free-space reading(s) across ${WORKFLOWS.length} workflow(s), the ${lastFloor} GiB default floor before the heavy step (overridable via CMSLEARN_RUNNER_FLOOR_GIB, with its source printed), bounded cleanup (dangling images, stopped containers), and the vcpkg archive cache kept with its reason`,
  );
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
