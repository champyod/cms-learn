#!/usr/bin/env bun
// The CI-parity gate: the workflow's fast-lane commands and the fast tier's step list must not drift apart.
//
// The workflow runs the gates one command at a time (job granularity, and the C++ lanes' containers), while
// tools/gate-fast.sh is the tier's one list. This reads both: every `bun run X` the workflow invokes must be a
// token the fast tier's steps contain, invoked exactly as the tier invokes it (extra arguments are a
// divergence, not a variation), unless the command belongs to a lane outside the fast tier and is listed in
// LANES with the reason; and the workflow must invoke the tier itself (`bun run gate:fast`), so every step the
// workflow lists one by one is also covered by the one list.
//
// Usage: bun run tools/check-ci-parity.ts [--root DIR]
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

const TIER = "tools/gate-fast.sh";
const FULL_TIER = "tools/gate-all.sh";
const WORKFLOWS = [".github/workflows/ci.yml", ".github/workflows/nightly.yml"] as const;

/** Commands the workflow runs that are not fast-tier steps, each with the lane that owns it. */
const LANES: readonly { command: string; reason: string }[] = [
  { command: "validate:falsify", reason: "the content gate's falsification: the nightly jobs run the falsification half" },
  { command: "check:registry:falsify", reason: "the registry gate's falsification: the nightly jobs run the falsification half" },
  { command: "check:references:falsify", reason: "the reference gate's falsification: the nightly jobs run the falsification half" },
  { command: "check:schema:falsify", reason: "the schema gate's falsification: the nightly jobs run the falsification half" },
  { command: "check:pm:falsify", reason: "the package-manager gate's falsification: the nightly jobs run the falsification half" },
  { command: "check:cli:falsify", reason: "the control-client gate's falsification: the nightly jobs run the falsification half" },
  { command: "falsify:templates", reason: "the template gate's falsifier: the nightly jobs run it" },
  { command: "falsify:island", reason: "the island gate's falsifier: the nightly jobs run it" },
  { command: "falsify:settings", reason: "the settings gate's falsifier: the nightly jobs run it" },
  { command: "check:stack:falsify", reason: "the stack gate's falsifier: the nightly jobs run it" },
  { command: "check:security:falsify", reason: "the security gate's falsifier: the nightly jobs run it" },
  { command: "check:security", reason: "the security scan: it needs the docker daemon, so the security job runs it and the gate container never can" },
  { command: "check:cli", reason: "the control client: checks the pure C++26 cmsctl target carries zero Rust manifests and zero database libraries" },
  { command: "check:visibility:falsify", reason: "the visibility gate's falsifier: the full lane runs it" },
  { command: "check:judge:falsify", reason: "the judge gate's falsifier: the full lane runs it" },
  { command: "check:pipeline:falsify", reason: "the pipeline gate's falsifier: the full lane runs it" },
  { command: "check:deploy", reason: "the deployment contract: it needs docker and lives in its own job" },
  { command: "check:deploy:falsify", reason: "the deployment contract's falsifier: its own job" },
  { command: "check:upgrade", reason: "the upgrade drill: it needs docker and lives in its own job" },
  { command: "check:upgrade:falsify", reason: "the upgrade drill's falsifier: its own job" },
  { command: "check:isolation", reason: "the sandbox gate: it drives the judge container and lives in its own job" },
  { command: "check:cpp", reason: "the full C++ gate: the fast tier runs check:cpp:fast; the full lane builds the api and runs clippy/tidy" },
  { command: "check:cpp:falsify", reason: "the full C++ gate's falsifier: the full lane runs it" },
  { command: "build:css", reason: "the published static asset the render case reads: built before the gate container runs" },
  { command: "check:brief-leak", reason: "a whole-tier stage the full lane runs directly: the fast tier does not carry it" },
  { command: "check:algo-leak", reason: "a whole-tier stage the full lane runs directly: the fast tier does not carry it" },
  { command: "check:claim", reason: "a whole-tier stage the full lane runs directly: the fast tier does not carry it" },
  { command: "check:objects", reason: "a whole-tier stage the full lane runs directly: the fast tier does not carry it" },
  { command: "check:restore", reason: "a whole-tier stage the full lane runs directly: the fast tier does not carry it" },
  { command: "check:restore:falsify", reason: "the restore drill's falsifier: it refuses with the drill on a runner that has no key or archive" },
  { command: "check:isolation:falsify", reason: "the sandbox gate's falsifier: the isolation job runs it" },
  { command: "falsify:runner-selfcheck", reason: "the runner's own refusal check: the gate matrix job runs it nightly" },
  { command: "check:db:falsify", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:content-db", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:unseen", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:generator", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:publish", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:render", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "falsify:claim", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "check:live:falsify", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "check:brief-leak:falsify", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "check:algo-leak:falsify", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
  { command: "check:objects:falsify", reason: "the falsification half of a whole-tier gate: the full lane runs it" },
];

interface Options {
  root: string;
}

function options(argv: readonly string[]): Options {
  let root = process.cwd();
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    }
  }
  return { root };
}

/** The fast tier's step keys, and the `bun run` names its commands contain. */
function tierCommands(root: string): { commands: string[]; names: Set<string> } {
  const text = readFileSync(join(root, TIER), "utf8");
  const commands: string[] = [];
  for (const match of text.matchAll(/\n  "([^"]+)"/g)) {
    const fields = (match[1] ?? "").split("|");
    if (fields.length >= 4) {
      commands.push(fields.slice(3).join("|"));
    }
  }
  const names = new Set<string>();
  for (const command of commands) {
    for (const found of command.matchAll(/bun run ([a-z][a-z0-9:_-]*)/g)) {
      names.add(found[1] ?? "");
    }
  }
  const keys = new Set<string>();
  for (const match of text.matchAll(/\n  "([^"|]+)\|/g)) {
    keys.add(match[1] ?? "");
  }
  return { commands, names, keys };
}

/** Whole-tier entries that are the tier's own bodies, covered by the jobs that run their steps. */
const STAGE_ALIASES: readonly { stage: string; reason: string }[] = [
  { stage: "gate", reason: "content + references: their jobs run validate and check:references directly" },
  { stage: "gate:deploy", reason: "the deployment job runs its contract and its falsifier" },
  { stage: "gate:cpp", reason: "the full C++ lane runs check:cpp and check:cpp:falsify, its two steps" },
  { stage: "check:security-matrix:falsify", reason: "the verification-harness job invokes the security-matrix falsifier directly via tools/falsify/runner.ts" },
  { stage: "check:e2e:falsify", reason: "the verification-harness job invokes the e2e falsifier directly via tools/falsify/runner.ts" },
  { stage: "check:bench:falsify", reason: "the verification-harness job invokes the bench falsifier directly via tools/falsify/runner.ts" },
  { stage: "check:supply-chain:falsify", reason: "the verification-harness job invokes the supply-chain falsifier directly via tools/falsify/runner.ts" },
  { stage: "check:supply-chain:scan", reason: "the verification-harness job runs the pinned Trivy scan directly on nightly/dispatch" },
];

/** The stages tools/gate-all.sh declares, as "name|label|dependencies" rows. */
function wholeTierStages(root: string): string[] {
  const text = readFileSync(join(root, FULL_TIER), "utf8");
  const stages: string[] = [];
  for (const match of text.matchAll(/\n  "([^"|]+)\|/g)) {
    stages.push(match[1] ?? "");
  }
  return stages;
}

function main(argv: readonly string[]): number {
  const { root } = options(argv);
  for (const file of [TIER, FULL_TIER, ...WORKFLOWS]) {
    if (!existsSync(join(root, file))) {
      console.error(`ci-parity FAILED: no ${file} at ${join(root, file)}`);
      return 2;
    }
  }
  const tier = tierCommands(root);
  const lanes = new Map(LANES.map((entry) => [entry.command, entry.reason]));
  const violations: string[] = [];
  let tierInvocations = 0;
  let laneInvocations = 0;
  let tierCall = false;
  const invokedNames = new Set<string>();

  for (const workflowFile of WORKFLOWS) {
    const workflow = readFileSync(join(root, workflowFile), "utf8");
    for (const [index, line] of workflow.split("\n").entries()) {
      const trimmed = line.trim();
      if (trimmed.startsWith("#")) {
        continue;
      }
      for (const match of line.matchAll(/bun run ([a-z][a-z0-9:_-]*)([^\n'"&;|]*)/g)) {
        const name = match[1] ?? "";
        const extra = (match[2] ?? "").trim();
        invokedNames.add(name);
        if (name === "gate:fast") {
          tierCall = true;
          continue;
        }
        if (tier.names.has(name)) {
          tierInvocations += 1;
          if (extra !== "") {
            violations.push(
              `${workflowFile}:${index + 1}: the workflow runs 'bun run ${name} ${extra}', but the fast tier declares 'bun run ${name}' — a step whose command differs is a divergence`,
            );
          }
          continue;
        }
        if (lanes.has(name)) {
          laneInvocations += 1;
          continue;
        }
        violations.push(
          `${workflowFile}:${index + 1}: the workflow runs 'bun run ${name}', which the fast tier does not declare and no lane reason lists`,
        );
      }
    }
  }

  if (!tierCall) {
    violations.push(
      "the workflow never invokes the fast tier: add a 'bun run gate:fast' step, or the tier list and the workflow's list have no shared source",
    );
  }

  const invoked = new Set<string>(invokedNames);
  const aliases = new Map(STAGE_ALIASES.map((entry) => [entry.stage, entry.reason]));
  const wholeTier = wholeTierStages(root);
  const fastKeys = tier.keys;
  const viaAll = invoked.has("gate:all");
  let direct = 0;
  let viaFast = 0;
  for (const stage of wholeTier) {
    if (invoked.has(stage)) {
      direct += 1;
      continue;
    }
    if (tierCall && fastKeys.has(stage)) {
      viaFast += 1;
      continue;
    }
    if (viaAll || aliases.has(stage)) {
      continue;
    }
    violations.push(
      `tools/gate-all.sh stage '${stage}' is unreachable from the workflow — invoke it directly, run a tier that contains it, or cover it with a lane reason`,
    );
  }

  if (violations.length > 0) {
    console.error("ci-parity FAILED");
    for (const violation of violations) {
      console.error(`  ${violation}`);
    }
    return 1;
  }
  console.log(
    `  ${tierInvocations} fast-tier invocation(s), ${laneInvocations} other-lane command(s); the workflow invokes the fast tier (bun run gate:fast); of ${wholeTier.length} whole-tier stage(s), ${direct} are invoked directly and ${viaFast} are covered through the fast tier${viaAll ? ", and the whole tier is invoked" : ""}`,
  );
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
