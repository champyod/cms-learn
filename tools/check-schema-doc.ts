#!/usr/bin/env bun
// The schema-document gate: every table the schema creates is named in docs/schema.md, or the document is
// silent about a table a reader would trust it to describe. The document is written by hand — the gate only
// checks that no table escapes it, it never generates or rewrites a line.
//
// Usage: bun run tools/check-schema-doc.ts [--root DIR]
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";

const SCHEMA_DIR = "deploy/schema";
const DOCUMENT = "docs/schema.md";

function main(argv: readonly string[]): number {
  let root = process.cwd();
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    }
  }
  let files: string[];
  try {
    files = readdirSync(join(root, SCHEMA_DIR)).filter((name) => name.endsWith(".sql"));
  } catch {
    console.error(`schema-doc FAILED: no ${SCHEMA_DIR} at ${join(root, SCHEMA_DIR)}`);
    return 2;
  }
  let document: string;
  try {
    document = readFileSync(join(root, DOCUMENT), "utf8");
  } catch {
    console.error(`schema-doc FAILED: no ${DOCUMENT} at ${join(root, DOCUMENT)}`);
    return 2;
  }

  const tables: string[] = [];
  for (const file of files) {
    const text = readFileSync(join(root, SCHEMA_DIR, file), "utf8");
    for (const match of text.matchAll(/CREATE TABLE ([a-z_][a-z0-9_]*) \(/g)) {
      if (!tables.includes(match[1] ?? "")) {
        tables.push(match[1] ?? "");
      }
    }
  }
  if (tables.length === 0) {
    console.error("schema-doc FAILED: the schema creates no tables — nothing was checked");
    return 1;
  }

  const missing: string[] = [];
  for (const table of tables) {
    const mentioned = new RegExp(`\\b${table}\\b`).test(document);
    if (!mentioned) {
      missing.push(table);
    }
  }

  if (missing.length > 0) {
    console.error("schema-doc FAILED");
    for (const table of missing) {
      console.error(`  ${table} is created in ${SCHEMA_DIR} and never mentioned in ${DOCUMENT} — say what it holds and what it guarantees, beside its neighbours`);
    }
    return 1;
  }
  console.log(`  ${tables.length} table(s) in ${SCHEMA_DIR}, all named in ${DOCUMENT}`);
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
