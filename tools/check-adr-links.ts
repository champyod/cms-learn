#!/usr/bin/env bun
// The ADR-link gate: a decision that was replaced must say so in its own file. Every "Supersedes:" line
// is followed to its target, and the target's status block has to name the superseding record back; a status
// block that names a superseding ADR which no file carries is refused too. The forms the records already use
// are accepted: a section note (with or without §), a whole-ADR note, a markdown link, and a target that is a
// document rather than an ADR — that one is not followed, because there is no decision file to reconcile.
//
// Usage: bun run tools/check-adr-links.ts [--root DIR]
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";

interface Decision {
  id: string;
  name: string;
  text: string;
  status: string;
  supersedes: { id: string; section: string }[];
}

const DECISIONS = "docs/decisions";

function options(argv: readonly string[]): string {
  let root = process.cwd();
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    }
  }
  return root;
}

/** The status block: from the line carrying "Status:" to the next blank line, so wrapped notes are included. */
function statusBlock(text: string): string {
  const lines = text.split("\n");
  const start = lines.findIndex((line) => line.includes("Status:") || line.includes("**Status:**"));
  if (start < 0) {
    return "";
  }
  const block: string[] = [];
  for (let index = start; index < lines.length; index++) {
    const line = lines[index] ?? "";
    if (line.trim() === "" && block.length > 0) {
      break;
    }
    block.push(line);
  }
  return block.join("\n");
}

/** ADR targets in the Supersedes line: "ADR 0002 §2", "0001 §2", "[0065](file.md)", rarely a document path. */
function supersedes(text: string): { id: string; section: string }[] {
  const marker = text.indexOf("Supersedes:");
  if (marker < 0) {
    return [];
  }
  // The segment ends at the next status separator (·) or the paragraph's blank line: the Numbering note
  // beside it names unclaimed numbers, which are not supersession targets.
  const rest = text.slice(marker + "Supersedes:".length);
  let segment = rest;
  for (const stop of ["\n\n", "·"]) {
    const index = segment.indexOf(stop);
    if (index >= 0) {
      segment = segment.slice(0, index);
    }
  }
  const targets: { id: string; section: string }[] = [];
  for (const match of segment.matchAll(/(?:ADR )?([0-9]{4})(?: §([0-9]+))?/g)) {
    targets.push({ id: match[1] ?? "", section: match[2] ?? "" });
  }
  return targets;
}

/** The IDs a status block says were superseded by something: "§2 superseded by 0004 and [0065](…) …". */
function supersededByals(status: string): string[] {
  const ids: string[] = [];
  for (const match of status.matchAll(/superseded by ([^·\n]*)/g)) {
    const phrase = match[1] ?? "";
    for (const id of phrase.matchAll(/([0-9]{4})/g)) {
      ids.push(id[1] ?? "");
    }
    for (const link of phrase.matchAll(/\[([0-9]{4})\]\(([^)]+)\)/g)) {
      if (!ids.includes(link[1] ?? "")) {
        ids.push(link[1] ?? "");
      }
    }
  }
  return ids;
}

function main(argv: readonly string[]): number {
  const root = options(argv);
  let files: string[];
  try {
    files = readdirSync(join(root, DECISIONS)).filter((name) => name.endsWith(".md"));
  } catch {
    console.error(`adr-links FAILED: no ${DECISIONS} at ${join(root, DECISIONS)}`);
    return 2;
  }
  const decisions: Decision[] = [];
  for (const file of files) {
    const id = /^([0-9]{4})-/.exec(file)?.[1];
    if (id === undefined) {
      continue;
    }
    const text = readFileSync(join(root, DECISIONS, file), "utf8");
    decisions.push({ id, name: file, text, status: statusBlock(text), supersedes: supersedes(text) });
  }
  const byId = new Map(decisions.map((decision) => [decision.id, decision]));

  const problems: string[] = [];
  let reconciled = 0;
  for (const decision of decisions) {
    for (const target of decision.supersedes) {
      const targetDecision = byId.get(target.id);
      const section = target.section === "" ? "" : ` §${target.section}`;
      if (targetDecision === undefined) {
        problems.push(`ADR ${decision.id} supersedes ${target.id}${section}, but no decision file carries ${target.id}`);
        continue;
      }
      if (!new RegExp(`\\b${decision.id}\\b`).test(targetDecision.status)) {
        problems.push(`ADR ${decision.id} supersedes ${target.id}${section}, but ${target.id}'s status does not record it — its status must name ${decision.id} at the place where its other status notes live`);
        continue;
      }
      if (target.section !== "" && !targetDecision.status.includes("§")) {
        problems.push(`ADR ${decision.id} supersedes ${target.id} §${target.section}, but ${target.id}'s status names no section — the note must say which section was replaced`);
        continue;
      }
      reconciled += 1;
    }
  }

  let notes = 0;
  for (const decision of decisions) {
    for (const source of supersededByals(decision.status)) {
      notes += 1;
      if (!byId.has(source)) {
        problems.push(`ADR ${decision.id}'s status names a superseding ADR ${source} which no decision file carries`);
      }
    }
  }

  if (problems.length > 0) {
    console.error("adr-links FAILED");
    for (const problem of problems) {
      console.error(`  ${problem}`);
    }
    return 1;
  }
  console.log(`  ${reconciled} supersession(s) reconciled in both directions across ${notes} status note(s)`);
  return 0;
}

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
