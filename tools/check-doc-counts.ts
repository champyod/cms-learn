#!/usr/bin/env bun
// The doc-counts gate: a document may quote a registry count only while the registry still prints it.
//
// The plan is prose, and a number copied into prose by hand is a stale number waiting for its commit to
// land. This reads the counts line in FEATURES.md — the one check:registry itself compares against the
// rows — and every "N shipped, M partial, K planned" quoted on a line that names check:registry, and fails
// by name when they disagree. A document that names the command and quotes no number has nothing to drift.
//
// Usage: bun run tools/check-doc-counts.ts [--root DIR] [--plan FILE]
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

const COUNTS = /\*\*(\d+) shipped · (\d+) partial · (\d+) planned\*\* \((\d+) features\)/;
const QUOTED = /check:registry[\s\S]{0,120}?(\d+) shipped,\s*(\d+) partial,\s*(\d+) planned/g;

interface Options {
  root: string;
  plan: string;
}

function options(argv: readonly string[]): Options {
  let root = process.cwd();
  let plan = "";
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    } else if (argv[index] === "--plan" && argv[index + 1] !== undefined) {
      plan = argv[++index];
    }
  }
  return { root, plan: plan === "" ? join(root, "docs/plan.md") : plan };
}

function main(argv: readonly string[]): number {
  const { root, plan } = options(argv);
  const features = join(root, "FEATURES.md");
  if (!existsSync(features)) {
    console.error(`doc-counts FAILED: no FEATURES.md at ${features}`);
    return 2;
  }
  const counts = COUNTS.exec(readFileSync(features, "utf8"));
  if (counts === null) {
    console.error(`doc-counts FAILED: FEATURES.md has no 'Counts at last update' line to compare against`);
    return 2;
  }
  const declared = { shipped: counts[1], partial: counts[2], planned: counts[3] };

  if (!existsSync(plan)) {
    console.error(`doc-counts FAILED: no document at ${plan}`);
    return 2;
  }
  const text = readFileSync(plan, "utf8");
  const violations: string[] = [];
  let quoted = 0;
  for (const match of text.matchAll(QUOTED)) {
    quoted += 1;
    if (match[1] !== declared.shipped || match[2] !== declared.partial || match[3] !== declared.planned) {
      const line = text.slice(0, match.index).split("\n").length;
      violations.push(
        `docs/plan.md:${line}: quotes check:registry ${match[1]} shipped, ${match[2]} partial, ${match[3]} planned; FEATURES.md's counts line says ${declared.shipped} shipped, ${declared.partial} partial, ${declared.planned} planned`,
      );
    }
  }
  if (violations.length > 0) {
    console.error("doc-counts FAILED");
    for (const violation of violations) {
      console.error(`  ${violation}`);
    }
    return 1;
  }
  console.log(
    `  ${quoted} quoted registry count(s) checked against FEATURES.md's line (${declared.shipped} shipped, ${declared.partial} partial, ${declared.planned} planned)`,
  );
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
