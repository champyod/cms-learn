#!/usr/bin/env bun
// The gate-reach gate: every gate script is invoked by a tier, or says why it is deliberately out.
//
// A gate nothing runs is a promise nobody keeps. The five tier scripts in package.json are the definition:
// their bodies, the shell scripts they invoke and the scripts those in turn run form one closure, and every
// name starting with check, falsify, validate or vocab must appear in it. A gate kept out on purpose is
// recorded in DELIBERATELY_OUT with the sentence that says why; a gate kept out by nobody's decision is
// named here so it cannot be missed again — the state this check exists to end. Shell scripts under tools/
// get the same treatment: one that no package script, runner case, tier or CI job invokes must be listed in
// MANUAL_TOOLS with the reason it is run by hand.
//
// Usage: bun run tools/check-gate-reach.ts [--root DIR] [--package FILE]
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";

const TIERS = ["gate", "gate:all", "gate:fast", "gate:deploy", "gate:cpp"] as const;
const PREFIXES = ["check", "falsify", "validate", "vocab"] as const;

/** Gates deliberately kept out of every tier, each with the reason. Nothing is out today; a row added here must say why. */
const DELIBERATELY_OUT: readonly { name: string; reason: string }[] = [
  {
    name: "check:templates-win",
    reason:
      "Windows PowerShell mirror of check:templates, which the tiers run; it exists for local verification on Windows only",
  },
];

/** Case files exercised another way, each with the reason. Nothing is listed today. */
const EXERCISED_ELSEWHERE: readonly { name: string; reason: string }[] = [];

/** Shell scripts under tools/ that are run by hand, each with the reason no tier or CI job invokes them. */
const MANUAL_TOOLS: readonly { name: string; reason: string }[] = [
  {
    name: "render-assets.sh",
    reason: "renders the committed rasters from the SVG masters after a design change; run by hand (tools/README.md)",
  },
  {
    name: "check-live-wave2.sh",
    reason: "Wave 2 live PostgreSQL harness: runs by hand against a scratch cluster for the Wave 2 join proof",
  },
  {
    name: "check-live-wave3.sh",
    reason: "Wave 3 live PostgreSQL harness: runs by hand against a scratch cluster for the Wave 3 join proof",
  },
  {
    name: "check-live-wave4.sh",
    reason: "Wave 4 live PostgreSQL harness: runs by hand against a scratch cluster for the Wave 4 join proof",
  },
];

interface Options {
  root: string;
  packageFile: string;
}

function options(argv: readonly string[]): Options {
  let root = process.cwd();
  let packageFile = "";
  for (let index = 0; index < argv.length; index++) {
    const argument = argv[index];
    if (argument === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    } else if (argument === "--package" && argv[index + 1] !== undefined) {
      packageFile = argv[++index];
    }
  }
  return { root, packageFile: packageFile === "" ? join(root, "package.json") : packageFile };
}

const isGateScript = (name: string): boolean =>
  (PREFIXES as readonly string[]).includes(name.split(":")[0] ?? "");

/** One closure: the five tiers, the scripts they name, and the shell files those invoke. */
function reachable(root: string, scripts: Readonly<Record<string, string>>): Set<string> {
  const reached = new Set<string>();
  const scannedScripts = new Set<string>();
  const scannedFiles = new Set<string>();

  const scan = (text: string): void => {
    for (const match of text.matchAll(/bun run ([A-Za-z][\w:-]*)/g)) {
      const name = match[1] ?? "";
      if (!Object.hasOwn(scripts, name)) {
        continue;
      }
      reached.add(name);
      if (scannedScripts.has(name)) {
        continue;
      }
      scannedScripts.add(name);
      scan(scripts[name] ?? "");
    }
    for (const match of text.matchAll(/bash(?: -c)? ([A-Za-z0-9_./-]+\.sh)/g)) {
      const file = join(root, match[1] ?? "");
      if (!existsSync(file) || scannedFiles.has(file)) {
        continue;
      }
      scannedFiles.add(file);
      scan(readFileSync(file, "utf8"));
    }
  };

  for (const tier of TIERS) {
    reached.add(tier);
    scan(scripts[tier] ?? "");
  }
  return reached;
}

/** Every `tools/<name>.sh` named by a package script, a runner case, CI or another shell script — i.e. invoked. */
function invokedShellScripts(root: string, scripts: Readonly<Record<string, string>>): Set<string> {
  const mentioned = new Set<string>();
  const scanned = new Set<string>();
  const scan = (text: string): void => {
    for (const match of text.matchAll(/tools\/([A-Za-z0-9_-]+\.sh)/g)) {
      mentioned.add(match[1] ?? "");
    }
  };
  for (const body of Object.values(scripts)) {
    scan(body);
  }
  for (const workflow of [".github/workflows/ci.yml", ".github/workflows/nightly.yml"]) {
    const file = join(root, workflow);
    if (existsSync(file)) {
      scan(readFileSync(file, "utf8"));
    }
  }
  const caseDir = join(root, "tools/falsify/cases");
  if (existsSync(caseDir)) {
    for (const entry of readdirSync(caseDir).filter((name) => name.endsWith(".ts"))) {
      const text = readFileSync(join(caseDir, entry), "utf8");
      for (const match of text.matchAll(/args:\s*\[([^\]]*)\]/g)) {
        scan(match[1] ?? "");
      }
    }
  }
  let grew = true;
  while (grew) {
    grew = false;
    for (const name of [...mentioned]) {
      if (scanned.has(name)) {
        continue;
      }
      scanned.add(name);
      const file = join(root, "tools", name);
      if (!existsSync(file)) {
        continue;
      }
      scan(readFileSync(file, "utf8"));
      grew = true;
    }
  }
  return mentioned;
}

function main(argv: readonly string[]): number {
  const { root, packageFile } = options(argv);
  if (!existsSync(packageFile)) {
    console.error(`gate-reach FAILED: no package.json at ${packageFile}`);
    return 2;
  }
  const manifest = JSON.parse(readFileSync(packageFile, "utf8")) as { scripts?: Record<string, string> };
  const scripts = manifest.scripts ?? {};
  const reached = reachable(root, scripts);

  const violations: string[] = [];
  for (const tier of TIERS) {
    if (!Object.hasOwn(scripts, tier)) {
      violations.push(`tier ${tier} is not declared in package.json`);
    }
  }
  const outReasons = new Map(DELIBERATELY_OUT.map((entry) => [entry.name, entry.reason]));
  for (const entry of DELIBERATELY_OUT) {
    if (!Object.hasOwn(scripts, entry.name)) {
      violations.push(`${entry.name} is listed deliberately out, but package.json declares no such script`);
    }
    if (reached.has(entry.name)) {
      violations.push(`${entry.name} is listed deliberately out, but a tier reaches it`);
    }
    if (entry.reason.trim() === "") {
      violations.push(`${entry.name} is listed deliberately out without a reason`);
    }
  }

  const shellDir = join(root, "tools");
  const shellFiles = existsSync(shellDir) ? readdirSync(shellDir).filter((entry) => entry.endsWith(".sh")) : [];
  const invokedShell = invokedShellScripts(root, scripts);
  const manualReasons = new Map(MANUAL_TOOLS.map((entry) => [entry.name, entry.reason]));
  for (const entry of MANUAL_TOOLS) {
    if (!existsSync(join(shellDir, entry.name))) {
      violations.push(`${entry.name} is listed manual, but tools/${entry.name} does not exist`);
    }
    if (invokedShell.has(entry.name)) {
      violations.push(`${entry.name} is listed manual, but a package script, case or CI job invokes it`);
    }
    if (entry.reason.trim() === "") {
      violations.push(`${entry.name} is listed manual without a reason`);
    }
  }
  for (const name of shellFiles) {
    if (invokedShell.has(name) || manualReasons.has(name)) {
      continue;
    }
    violations.push(
      `${name} under tools/ is a shell script that no package script, tier, case or CI job invokes, and MANUAL_TOOLS gives no reason — wire it, delete it, or say why it is manual`,
    );
  }

  const caseDir = join(root, "tools/falsify/cases");
  const caseFiles = existsSync(caseDir) ? readdirSync(caseDir).filter((entry) => entry.endsWith(".ts")) : [];
  const runIds = new Set<string>();
  for (const body of Object.values(scripts)) {
    for (const match of body.matchAll(/runner\.ts\s+([a-z0-9_-]+)/g)) {
      runIds.add(match[1] ?? "");
    }
  }
  const exercised = new Map(EXERCISED_ELSEWHERE.map((entry) => [entry.name, entry.reason]));
  for (const entry of EXERCISED_ELSEWHERE) {
    if (!caseFiles.includes(entry.name)) {
      violations.push(`${entry.name} is listed as exercised another way, but tools/falsify/cases/${entry.name} does not exist`);
    }
    if (entry.reason.trim() === "") {
      violations.push(`${entry.name} is listed as exercised another way without a reason`);
    }
  }
  for (const name of caseFiles) {
    const ids = [...new Set([...readFileSync(join(caseDir, name), "utf8").matchAll(/id:\s*"([a-z0-9:_-]+)"/g)].map((match) => match[1] ?? ""))];
    if (ids.length === 0) {
      violations.push(`${name} in tools/falsify/cases declares no gate id, so no script can be known to run it`);
      continue;
    }
    if (ids.some((id) => runIds.has(id)) || exercised.has(name)) {
      continue;
    }
    violations.push(
      `${name} in tools/falsify/cases declares gate "${ids.join(", ")}" and no script runs it — add a <gate>:falsify script that calls tools/falsify/runner.ts with that id, or record it in EXERCISED_ELSEWHERE with the reason`,
    );
  }

  const gateNames = Object.keys(scripts).filter(isGateScript).sort();
  for (const name of gateNames) {
    if (reached.has(name) || outReasons.has(name)) {
      continue;
    }
    violations.push(
      `${name} is a gate that no tier reaches — the tiers are ${TIERS.join(", ")}; wire it into the tier it belongs to, or record it in DELIBERATELY_OUT with the reason it is out`,
    );
  }

  if (violations.length > 0) {
    console.error("gate-reach FAILED");
    for (const violation of violations) {
      console.error(`  ${violation}`);
    }
    return 1;
  }
  const reachedGates = gateNames.filter((name) => reached.has(name)).length;
  const invokedShellCount = shellFiles.filter((name) => invokedShell.has(name)).length;
  console.log(
    `  ${gateNames.length} gate script(s): ${reachedGates} reached from the tiers, ${outReasons.size} deliberately out; ` +
      `${shellFiles.length} shell script(s): ${invokedShellCount} invoked, ${manualReasons.size} manual; ` +
      `${caseFiles.length} case file(s): ${caseFiles.filter((name) => [...readFileSync(join(caseDir, name), "utf8").matchAll(/id:\s*"([a-z0-9:_-]+)"/g)].some((match) => runIds.has(match[1] ?? "")) || exercised.has(name)).length} run, ${exercised.size} exercised another way`,
  );
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
