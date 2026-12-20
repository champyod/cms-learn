import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, readlinkSync, realpathSync, rmSync, symlinkSync } from "node:fs";
import { dirname, join, relative } from "node:path";

import type { FalsifyCase, Gate, GateCommand } from "./contract.ts";
import { GATES } from "./cases.ts";
import { CONTENT_DB_GATE } from "./cases/content_db.ts";
import { GATE_REACH_GATE } from "./cases/gate_reach.ts";
import { PUBLISH_GATE } from "./cases/publish.ts";
import { RENDER_GATE } from "./cases/render.ts";
import { UNSEEN_GATE } from "./cases/unseen.ts";
import { GATE_NEEDS_CHECK_GATE } from "../check-gate-needs.ts";
import { applyPlant } from "./plants.ts";
import { summaryLine, verdictFor, type CommandResult, type Outcome } from "./report.ts";
import { openCaseRoot, openScratch } from "./scratch.ts";
import { reason } from "./text.ts";

const REPO = realpathSync(join(import.meta.dir, "../.."));
const COMMAND_NOT_FOUND = 127;
const GATE_TIMEOUT_MS = 10 * 60_000;

/** What one gate run produced: every verdict it computed, plus the run-level failure that stopped it, if any. */
export interface GateEvaluation {
  outcomes: readonly Outcome[];
  failure: string | null;
}

const substitute = (text: string, root: string): string => text.replaceAll("{root}", root).replaceAll("{repo}", REPO);

function hashTree(root: string): string {
  const lines: string[] = [];
  const walk = (dir: string): void => {
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      const path = join(dir, entry.name);
      if (entry.isDirectory()) {
        lines.push(`${relative(root, path)}:dir`);
        walk(path);
      } else if (entry.isSymbolicLink()) lines.push(`${relative(root, path)}:link:${readlinkSync(path)}`);
      else lines.push(`${relative(root, path)}:${createHash("sha256").update(readFileSync(path)).digest("hex")}`);
    }
  };
  walk(root);
  return createHash("sha256").update(lines.sort().join("\n")).digest("hex");
}

const stagedSource = (entry: string): string => {
  const source = join(REPO, entry);
  if (!existsSync(source)) {
    throw new Error(`staged entry "${entry}" is not in the repository — the gate's stage list expects it; check the case that declares it`);
  }
  return source;
};

/** Why a linked entry is absent: build state comes from the build the presets run, a package directory from bun. */
const linkedRefusal = (gateId: string, entry: string): string =>
  entry.startsWith("build/")
    ? `build state is not installed — the "${gateId}" gate links "${entry}" and it is absent, so install the vcpkg packages the build tree holds: set VCPKG_ROOT and run \`cmake --preset safety\` (CMakePresets.json), or install the ports with vcpkg`
    : `dependencies are not installed — the "${gateId}" gate links "${entry}" and it is absent, so run \`bun install\` in the repository first`;

const linkedSource = (gateId: string, entry: string): string => {
  const source = join(REPO, entry);
  if (!existsSync(source)) throw new Error(linkedRefusal(gateId, entry));
  return source;
};

function stageTree(gate: Gate, root: string): void {
  for (const entry of gate.stage) cpSync(stagedSource(entry), join(root, entry), { recursive: true });
  for (const entry of gate.link ?? []) {
    mkdirSync(dirname(join(root, entry)), { recursive: true });
    symlinkSync(linkedSource(gate.id, entry), join(root, entry), "dir");
  }
}

const onPath = (command: string): boolean => {
  const path = process.env.PATH ?? "";
  return path.split(":").some((directory) => directory !== "" && existsSync(join(directory, command)));
};

/** One refusal for the run when the tree cannot stage the gate at all — before any case is judged. */
function preflight(gate: Gate): string | null {
  const missingCommands = (gate.requires ?? []).filter((requirement) => !onPath(requirement.command));
  if (missingCommands.length > 0) {
    const provide = [...new Set(missingCommands.map((requirement) => requirement.provide))].join("; ");
    return `the "${gate.id}" gate needs ${missingCommands.map((requirement) => requirement.command).join(", ")} — ${provide}`;
  }
  const missingNeeds = (gate.needs ?? []).filter((entry) => !existsSync(join(REPO, entry)));
  if (missingNeeds.length > 0) {
    return `the "${gate.id}" gate needs a build that is missing — ${missingNeeds.join(", ")}; build it with \`cmake --preset safety\` then \`cmake --build --preset safety\` (CMakePresets.json)`;
  }
  for (const entry of gate.stage) {
    if (!existsSync(join(REPO, entry))) {
      return `staged entry "${entry}" is not in the repository — the "${gate.id}" gate's stage list expects it; check the case that declares it`;
    }
  }
  for (const entry of gate.link ?? []) {
    if (!existsSync(join(REPO, entry))) return linkedRefusal(gate.id, entry);
  }
  return null;
}

function caseEnv(command: GateCommand, root: string): NodeJS.ProcessEnv {
  const env: NodeJS.ProcessEnv = { ...process.env };
  for (const [key, value] of Object.entries(command.env ?? {})) env[key] = substitute(value, root);
  return env;
}

function runCommand(command: GateCommand, root: string, env: NodeJS.ProcessEnv): CommandResult {
  const args = command.args.map((arg) => substitute(arg, root));
  const cwd = command.cwd === undefined ? root : substitute(command.cwd, root);
  const result = spawnSync(command.command, args, { cwd, env, encoding: "utf8", maxBuffer: 32 * 1024 * 1024, timeout: GATE_TIMEOUT_MS });
  if (result.error !== undefined) {
    if ((result.error as NodeJS.ErrnoException).code === "ETIMEDOUT") {
      throw new Error(`the gate command timed out after ${GATE_TIMEOUT_MS} ms: ${command.command} ${args.join(" ")}`);
    }
    throw new Error(`cannot run ${command.command}: ${result.error.message}`);
  }
  return { status: result.status ?? COMMAND_NOT_FOUND, output: `${result.stdout ?? ""}${result.stderr ?? ""}` };
}

function judgeCase(testCase: FalsifyCase, gate: Gate, root: string): Outcome {
  try {
    stageTree(gate, root);
    const command = testCase.command ?? gate.command;
    const env = caseEnv(command, root);
    const before = hashTree(root);
    const plants = testCase.plant ?? [];
    for (const plant of plants) applyPlant(plant, root, env);
    if (plants.length > 0 && hashTree(root) === before) {
      return { line: `SETUP FAILED  ${testCase.name} — the plant changed nothing in the staged tree (stale pattern?)`, ok: false };
    }
    return verdictFor(testCase, runCommand(command, root, env));
  } catch (error) {
    return { line: `SETUP FAILED  ${testCase.name} — ${reason(error)}`, ok: false };
  }
}

interface CaseResult {
  outcome: Outcome;
  teardown: string | null;
}

const removeCaseRoot = (root: string): string | null => {
  try {
    rmSync(root, { recursive: true, force: true });
    return null;
  } catch (error) {
    return reason(error);
  }
};

function runCase(testCase: FalsifyCase, gate: Gate): CaseResult {
  let root: string;
  try {
    root = openCaseRoot();
  } catch (error) {
    return { outcome: { line: `SETUP FAILED  ${testCase.name} — cannot create a case tree: ${reason(error)}`, ok: false }, teardown: null };
  }
  const outcome = judgeCase(testCase, gate, root);
  return { outcome, teardown: removeCaseRoot(root) };
}

/** Runs every case in its own staged tree, collecting verdicts; a run-level failure is returned, never thrown. */
export function evaluateGate(gate: Gate): GateEvaluation {
  const refusal = preflight(gate);
  if (refusal !== null) return { outcomes: [], failure: refusal };
  const outcomes: Outcome[] = [];
  let failure: string | null = null;
  let release: (() => void) | null = null;
  try {
    release = openScratch();
    for (const testCase of gate.cases) {
      const result = runCase(testCase, gate);
      outcomes.push(result.outcome);
      if (result.teardown !== null) {
        const named = `teardown failed for ${testCase.name}: ${result.teardown}`;
        failure = failure === null ? named : `${failure}; ${named}`;
      }
    }
  } catch (error) {
    failure = reason(error);
  } finally {
    if (release !== null) {
      try {
        release();
      } catch (error) {
        failure = failure === null ? reason(error) : `${failure}; ${reason(error)}`;
      }
    }
  }
  return { outcomes, failure };
}

const ALL_GATES: readonly Gate[] = [
  ...GATES,
  GATE_REACH_GATE,
  PUBLISH_GATE,
  RENDER_GATE,
  UNSEEN_GATE,
  CONTENT_DB_GATE,
  GATE_NEEDS_CHECK_GATE,
];

const printCases = (gate: Gate): void => {
  for (const item of gate.cases) console.log(`${gate.id}\t${item.name}`);
};

function gateByIdOrExit(id: string): Gate | null {
  const gate = ALL_GATES.find((candidate) => candidate.id === id);
  if (gate === undefined) {
    console.error(`no gate named "${id}"; known gates: ${ALL_GATES.map((candidate) => candidate.id).join(", ")}`);
    return null;
  }
  return gate;
}

function runGate(gate: Gate): number {
  const evaluation = evaluateGate(gate);
  if (evaluation.outcomes.length === 0 && evaluation.failure !== null) {
    console.error(`falsification refused: ${evaluation.failure}`);
    return 2;
  }
  evaluation.outcomes.forEach((outcome) => console.log(outcome.line));
  if (evaluation.failure !== null) console.error(`falsification run failed: ${evaluation.failure}`);
  const behaved = evaluation.outcomes.filter((outcome) => outcome.ok).length;
  console.log(summaryLine(behaved, evaluation.outcomes.length - behaved));
  return evaluation.failure === null && behaved === evaluation.outcomes.length ? 0 : 1;
}

function main(argv: readonly string[]): number {
  const usage = "usage: bun run tools/falsify/runner.ts <gate-id> | --list [gate-id]";
  const isList = argv[0] === "--list";
  const ids = isList ? argv.slice(1) : argv;
  if (ids.length > 1 || (!isList && ids.length !== 1)) {
    console.error(usage);
    return 2;
  }
  if (isList && ids.length === 0) {
    ALL_GATES.forEach(printCases);
    return 0;
  }
  const gate = gateByIdOrExit(ids[0]);
  if (gate === null) return 2;
  if (isList) {
    printCases(gate);
    return 0;
  }
  return runGate(gate);
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
