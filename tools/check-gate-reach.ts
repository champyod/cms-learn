#!/usr/bin/env bun
// The gate-reach gate: every gate script is invoked by a tier, or says why it is deliberately out.
//
// A gate nothing runs is a promise nobody keeps. The five tier scripts in package.json are the definition:
// their bodies, the shell scripts they invoke and the scripts those in turn run form one closure, and every
// name starting with check, falsify, validate or vocab must appear in it. A gate kept out on purpose is
// recorded in DELIBERATELY_OUT with the sentence that says why; a gate kept out by nobody's decision is
// named here so it cannot be missed again — the state this check exists to end.
//
// Usage: bun run tools/check-gate-reach.ts [--root DIR] [--package FILE]
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

const TIERS = ["gate", "gate:all", "gate:fast", "gate:deploy", "gate:cpp"] as const;
const PREFIXES = ["check", "falsify", "validate", "vocab"] as const;

/** Gates deliberately kept out of every tier, each with the reason. Nothing is out today; a row added here must say why. */
const DELIBERATELY_OUT: readonly { name: string; reason: string }[] = [];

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
  console.log(`  ${gateNames.length} gate script(s): ${reachedGates} reached from the tiers, ${outReasons.size} deliberately out`);
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
