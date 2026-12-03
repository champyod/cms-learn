#!/usr/bin/env bun
// The feature-gates gate: every shipped row names the gate that exercises it, or says why no gate covers it.
//
// "Shipped" answers what code exists; the gate answers whether anything runs it. This reads the state and
// evidence columns of FEATURES.md, takes the set of gates from package.json (and the files their commands run),
// and refuses a row that names neither — naming it by id. A row may instead say "unproven by a gate: <reason>",
// which is the honest alternative when the proof is only a commit, a document or a decision.
//
// Usage: bun run tools/check-feature-gates.ts [--root DIR] [--features FILE]
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

const GATE_HEADS = ["check", "falsify", "validate", "vocab"];
const TIERS = ["gate", "gate:all", "gate:fast", "gate:deploy", "gate:cpp", "gate:schema"];
const REASON = /unproven by a gate:[\s]*([^—\n]+)/;

interface Options {
  root: string;
  features: string;
}

function options(argv: readonly string[]): Options {
  let root = process.cwd();
  let features = "";
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    } else if (argv[index] === "--features" && argv[index + 1] !== undefined) {
      features = argv[++index];
    }
  }
  return { root, features: features === "" ? join(root, "FEATURES.md") : features };
}

interface GateSet {
  names: Set<string>;
  files: Set<string>;
}

function gates(root: string): GateSet {
  const manifest = JSON.parse(readFileSync(join(root, "package.json"), "utf8")) as { scripts?: Record<string, string> };
  const scripts = manifest.scripts ?? {};
  const names = new Set<string>();
  const files = new Set<string>();
  for (const tier of TIERS) {
    names.add(tier);
  }
  for (const [name, body] of Object.entries(scripts)) {
    if (GATE_HEADS.includes(name.split(":")[0] ?? "")) {
      names.add(name);
    }
    for (const match of body.matchAll(/tools\/([A-Za-z0-9_./-]+\.(?:sh|ts))/g)) {
      files.add(match[1] ?? "");
    }
  }
  return { names, files };
}

function main(argv: readonly string[]): number {
  const { root, features } = options(argv);
  if (!existsSync(features)) {
    console.error(`feature-gates FAILED: no FEATURES.md at ${features}`);
    return 2;
  }
  const { names, files } = gates(root);
  const violations: string[] = [];
  let shipped = 0;
  let gated = 0;
  let explained = 0;
  const lines = readFileSync(features, "utf8").split("\n");
  for (const [index, line] of lines.entries()) {
    if (!line.startsWith("| F-")) {
      continue;
    }
    const cells = line.trim().replace(/^\||\|$/g, "").split("|").map((cell) => cell.trim());
    if (cells.length < 5 || cells[3] !== "●") {
      continue;
    }
    shipped += 1;
    const id = cells[0] ?? "";
    const evidence = cells[4] ?? "";
    const reason = REASON.exec(evidence);
    if (reason !== null && (reason[1] ?? "").trim() !== "") {
      explained += 1;
      continue;
    }
    if (evidence.includes("unproven by a gate:") && (reason?.[1] ?? "").trim() === "") {
      violations.push(`FEATURES.md:${index + 1}: ${id} says "unproven by a gate" but gives no reason after the colon`);
      continue;
    }
    const cited = new Set<string>();
    const unknown: string[] = [];
    for (const match of evidence.matchAll(/`([a-z][a-z0-9:_-]*)`/g)) {
      const named = match[1] ?? "";
      if (names.has(named)) {
        cited.add(named);
      }
    }
    for (const match of evidence.matchAll(/(\b(?:check|falsify|validate|vocab):[a-z0-9:_-]+)/g)) {
      const named = match[1] ?? "";
      if (names.has(named)) {
        cited.add(named);
      } else {
        unknown.push(named);
      }
    }
    for (const named of unknown) {
      violations.push(`FEATURES.md:${index + 1}: ${id} names ${named}, which package.json does not define`);
    }
    const citesGateFile = [...files].some((file) => evidence.includes(`tools/${file}`));
    if (cited.size > 0 || citesGateFile) {
      gated += 1;
      continue;
    }
    violations.push(
      `FEATURES.md:${index + 1}: ${id} is shipped but names no gate and gives no reason — add the gate that would fail without it, or "unproven by a gate: <reason>"`,
    );
  }

  if (violations.length > 0) {
    console.error("feature-gates FAILED");
    for (const violation of violations) {
      console.error(`  ${violation}`);
    }
    return 1;
  }
  console.log(`  ${shipped} shipped row(s): ${gated} name a gate, ${explained} give the reason no gate covers them`);
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
