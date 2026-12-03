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

const WORKFLOW = ".github/workflows/ci.yml";
const FLOOR = /floor_gib=([0-9]+)/;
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
  const path = join(root, WORKFLOW);
  let text: string;
  try {
    text = readFileSync(path, "utf8");
  } catch {
    console.error(`ci-disk FAILED: no workflow at ${path}`);
    return 2;
  }
  const problems: string[] = [];
  const measurements = (text.match(/df -h/g) ?? []).length;
  const floor = FLOOR.exec(text);
  const heavy = text.indexOf("fast tier (every push)");
  const floorIndex = floor === null ? -1 : text.indexOf(floor[0]);
  const afterMeasurement = text.lastIndexOf("df -h");

  if (measurements === 0) {
    problems.push("the workflow has no disk step that reports free space — add a step that prints `df -h` before the build");
  } else if (measurements < 2) {
    problems.push("the workflow reports free space in only one place — the measurement must run before the build and once more after the job");
  }
  if (floor === null) {
    problems.push("the workflow asserts no disk floor — the step before the build must set `floor_gib=<GiB>` and compare free space against it");
  } else if (floorIndex < 0 || (heavy >= 0 && floorIndex > heavy)) {
    problems.push("the floor is not checked before the heavy step — it must run before `fast tier (every push)`");
  }
  if (heavy >= 0 && afterMeasurement < heavy) {
    problems.push("the after-the-job free-space reading is missing — the last reading must come after the heavy steps");
  }
  if (!text.includes(SHORTFALL)) {
    problems.push("the floor failure names no shortfall — it must print how many GiB are missing, not just that a floor was missed");
  }
  if (!text.includes(PRUNE_IMAGES) || !text.includes(PRUNE_CONTAINERS)) {
    problems.push("the bounded cleanup is missing — `docker image prune` and `docker container prune` must remove dangling images and stopped containers");
  }
  if (!text.includes(CACHE_REASON)) {
    problems.push("the step does not say why the vcpkg archive cache is kept — deleting it turns the next run into a from-source build of every port, and that reason must sit in the step's own comment");
  }

  if (problems.length > 0) {
    console.error("ci-disk FAILED");
    for (const problem of problems) {
      console.error(`  ${problem}`);
    }
    return 1;
  }
  console.log(
    `  ${measurements} free-space reading(s), the ${floor?.[1] ?? "?"} GiB floor before the heavy step, bounded cleanup (dangling images, stopped containers), and the vcpkg archive cache kept with its reason`,
  );
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
