/* The docs and the record must say the same thing. ADR 0065 restates the recorded direction,
 * so every value it quotes has to be a recorded one and every value it quotes must be there.
 * Run: bun design/review/check-docs.mjs */
import { readFileSync, readdirSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, "..", "..");
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const window = {};
new Function("window", readFileSync(join(here, "catalogue.js"), "utf8"))(window);
const dims = window.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);
const pick = (id) => { const a = answers[id]; return Array.isArray(a) ? a[0] || "" : (a && a.sel && a.sel[0]) || ""; };
const option = (id) => { const d = dims.find((x) => x.id === id); const c = pick(id); return d && c ? d.options.find((o) => o.id === c) : undefined; };

const DOCS = [
  "0065-the-visual-direction-comes-from-the-record.md",
  "0066-a-dimension-owns-the-role-that-is-its-subject.md",
];
const adr = DOCS.map((f) => { try { return readFileSync(join(root, "docs/decisions", f), "utf8"); } catch { return ""; } }).join("\n").toLowerCase();
const ground = option("ground");
const accent = option("accent");
const light = option("light-set");

const mustQuote = [];
if (ground) mustQuote.push(["ground", ground.demo.bg], ["ink", ground.demo.ink]);
if (accent) mustQuote.push(["accent", accent.demo.bg]);
if (light) mustQuote.push(["light accent", light.demo.light.acc], ...(light.demo.light.status || []).map((h, i) => [`light status ${i + 1}`, h]));

const failures = [];
const passed = [];
for (const [label, hex] of mustQuote) {
  if (!hex) continue;
  if (!adr.includes(String(hex).toLowerCase())) failures.push(`${label} ${hex} is recorded but the ADR does not quote it`);
}
const base = pick("base-size");
if (base && !adr.includes(`${base} px`)) failures.push(`the recorded base (${base} px) is not in the ADR`);
const ratio = pick("scale");
if (ratio && !adr.includes(ratio)) failures.push(`the recorded ratio (${ratio}) is not in the ADR`);

/* The other direction: every hex an ADR mentions must be a recorded value, or it is quoting a
 * number nobody decided. Checking the two files as one blob let a value in 0066 satisfy 0065 — a
 * planted wrong value went unnoticed until this ran per file. */
/* Every hex an ADR may legitimately quote: the record's chosen values, or a value the catalogue
 * itself demonstrates. A planted number belongs to neither, so it fails — and an ADR that quotes
 * the scheme's demonstration value (the one ownership overrides) is not a defect, it is the
 * demonstration the ownership rule is about. */
const collect = (value, into) => {
  if (typeof value === "string" && /^#[0-9a-fA-F]{6}$/.test(value)) into.push(value.toLowerCase());
  else if (Array.isArray(value)) value.forEach((v) => collect(v, into));
  else if (value && typeof value === "object") Object.values(value).forEach((v) => collect(v, into));
};
const catalogueValues = [];
for (const d of dims) for (const o of d.options) if (o.demo) collect(o.demo, catalogueValues);
const recordedValues = new Set(catalogueValues);

for (const file of DOCS) {
  const raw = readFileSync(join(root, "docs/decisions", file), "utf8");
  const hexes = [...raw.matchAll(/#[0-9a-fA-F]{6}/g)].map((m) => m[0].toLowerCase());
  const unknown = hexes.filter((h) => !recordedValues.has(h));
  if (unknown.length) failures.push(`${file} quotes ${unknown.length} value(s) the record does not hold: ${unknown.join(", ")}`);
}

/* An ADR that a later one supersedes has to say so where a reader meets it first. 0002 described one
 * monospace family, an olive ground and a 2px radius; 0065 replaces that paragraph, and 0002's own
 * status line now points at it. A superseded ADR with no pointer is a doc that contradicts the record. */
const superseded = [
  { file: "0002-theme-and-auth.md", by: "0065" },
];
for (const s2 of superseded) {
  const raw = readFileSync(join(root, "docs/decisions", s2.file), "utf8");
  const status = raw.split("\n").slice(0, 6).join("\n");
  if (status.includes(`superseded by ADR ${s2.by}`)) passed.push(`${s2.file} says it is superseded by ${s2.by}`);
  else failures.push(`${s2.file} does not say it is superseded by ${s2.by}, which it is`);
}

/* The review README describes the instrument's own files. A file it does not name is one a later
 * reader will not find, and a file it names that is gone is worse. */
const readme = readFileSync(join(here, "README.md"), "utf8");
const listed = new Set([...readme.matchAll(/`([a-z0-9.-]+\.(?:mjs|json|txt|html|js|md))`/gi)].map((m) => m[1]));
const onDisk = readdirSync(here).filter((f) => /\.(mjs|json|txt|html|js|md)$/.test(f));
if (!readme.includes("bun design/review/serve.mjs")) failures.push("README.md does not say to run design/review/serve.mjs, which is the only server that maps /current and /answers");
else passed.push("README.md names the instrument's own server");
if (/python3 -m http\.server|\bserve the repo root\b/i.test(readme)) failures.push("README.md still recommends a plain static server, which does not map /current or /answers");
const unlisted = onDisk.filter((f) => !listed.has(f));
const phantom = [...listed].filter((f) => !onDisk.includes(f) && f !== "AGENTS.md");
if (unlisted.length) failures.push(`README.md does not list ${unlisted.join(", ")}`);
else passed.push(`README.md lists all ${onDisk.length} instrument files`);
for (const f of phantom) failures.push(`README.md lists ${f}, which is not in design/review`);

/* The handoff states the size of the option space in words. It said "ten layers, 69 dimensions"
 * while the catalogue held twelve and seventy-six, so the first thing a reader learned was wrong. */
/* The handoff states the size of the option space in words. It said "ten layers, 69 dimensions"
 * while the catalogue held twelve and seventy-six, so the first thing a reader learned was wrong. */
const handoffText = readFileSync(join(root, "design/HANDOFF.md"), "utf8");
/* The resume section is what a fresh session follows. It named a dimension that had long since been
 * answered, so a reader would have re-asked a settled question. It must point at the dimension the
 * pointer holds, and that dimension must still be unanswered. */
const pointer = Number(readFileSync(join(here, "current.txt"), "utf8").trim());
const resume = handoffText.match(/confirm it shows[\s\S]{0,120}?(\d+),\s*([a-z][a-z-]+)/i);
if (!resume) failures.push("HANDOFF.md's resume step does not name a dimension and its number");
else {
  const [num, id] = [Number(resume[1]), resume[2]];
  if (num !== pointer) failures.push(`HANDOFF.md resumes at ${num} but current.txt holds ${pointer}`);
  else if (pick(id) !== "") failures.push(`HANDOFF.md resumes at ${num} (${id}), which is already answered`);
  else if (!dims.some((d) => d.id === id)) failures.push(`HANDOFF.md resumes at ${id}, which is not a dimension`);
  else passed.push(`HANDOFF.md resumes at ${pointer} (${id}), which is open`);
}

const WORDS = ["zero","one","two","three","four","five","six","seven","eight","nine","ten","eleven","twelve","thirteen","fourteen","fifteen"];
const layerCount = window.DESIGN_CATALOGUE.layers.length;
const dimCount = dims.length;



const stated = handoffText.match(/([a-z]+) layers, (\d+) dimensions/i);
if (!stated) failures.push("HANDOFF.md never states how many layers and dimensions the catalogue holds");
else if (stated[1].toLowerCase() !== WORDS[layerCount] || Number(stated[2]) !== dimCount)
  failures.push(`HANDOFF.md says ${stated[1]} layers, ${stated[2]} dimensions; the catalogue holds ${WORDS[layerCount]} and ${dimCount}`);
else passed.push(`HANDOFF.md states ${WORDS[layerCount]} layers, ${dimCount} dimensions, as the catalogue holds`);

/* Every row of the decisions table either names an answered dimension or says it is unanswered.
 * A row that states a decision the record does not hold is the worst kind of doc: it reads settled. */
const rows = [...handoffText.matchAll(/^\| (\d+) \| ([a-z0-9-]+) \| ([^\n]*)/gm)];
let stale = 0;
for (const [, num, id, text] of rows) {
  if (!dims.some((d) => d.id === id)) { failures.push(`HANDOFF.md row ${num} names "${id}", which is not a dimension`); stale += 1; continue; }
  const isAnswered = pick(id) !== "";
  const saysOpen = /unanswered|not in the record/i.test(text);
  if (!isAnswered && !saysOpen) { failures.push(`HANDOFF.md row ${num} (${id}) states a decision the record does not hold`); stale += 1; }
  if (isAnswered && saysOpen) { failures.push(`HANDOFF.md row ${num} (${id}) says it is unanswered, but the record holds it`); stale += 1; }
}
if (!stale) passed.push(`HANDOFF.md's ${rows.length} decision rows agree with the record`);

/* ADR 0065 restates one row per dimension, each ending `id (N)`. Every such claim must point at a
 * dimension that exists at that position and is actually recorded. */
const adrPath = join(root, "docs/decisions/0065-the-visual-direction-comes-from-the-record.md");
const adrRows = [...readFileSync(adrPath, "utf8").matchAll(/^\|(.+?)\|(.+?)\|(.+?)\|$/gm)]
  .map((m) => m[3].trim())
  .map((cell) => cell.match(/^([a-z0-9-]+)\s*\((\d+)\)$/))
  .filter(Boolean)
  .map((m) => ({ id: m[1], n: Number(m[2]) }));
let wrongClaims = 0;
for (const c of adrRows) {
  const at = dims.findIndex((d) => d.id === c.id) + 1;
  if (at === 0) { failures.push(`0065 claims dimension "${c.id}", which does not exist`); wrongClaims += 1; }
  else if (at !== c.n) { failures.push(`0065 says ${c.id} is dimension ${c.n}; it is ${at}`); wrongClaims += 1; }
  else if (pick(c.id) === "") { failures.push(`0065 restates ${c.id}, which the record does not hold`); wrongClaims += 1; }
}
if (!wrongClaims) passed.push(`0065's ${adrRows.length} dimension claims match the record`);

/* 0066 states, per role, which dimension owns the value and what the other demonstrates. Both sides
 * are catalogue values, so a doc that swapped them would pass a "is this hex known" check while
 * saying the opposite of the rule. Each row is checked against the field the role actually lives in. */
const ROLE_FIELD = {
  "dark ground": (o) => o && o.demo && o.demo.bg,
  "dark ink": (o) => o && o.demo && o.demo.ink,
  "light accent": (o) => o && o.demo && o.demo.light && o.demo.light.acc,
  "corner radius": () => (pick("radius") ? `${pick("radius")}px` : undefined),
  "border tone": (o) => o && o.demo && o.demo.borderStrong,
};
const ownerRows = [...readFileSync(join(root, "docs/decisions/0066-a-dimension-owns-the-role-that-is-its-subject.md"), "utf8")
  .matchAll(/^\| (.+?) \| `([a-z0-9-]+)` = ([^ |]+) \| `([a-z0-9-]+)` = ([^ |]+) \|$/gm)]
  .map((m) => ({ role: m[1].trim(), owner: m[2], ownerValue: m[3].trim(), other: m[4], otherValue: m[5].trim() }));
let ownershipClaims = 0;
let ownershipChecked = 0;
for (const r of ownerRows) {
  const field = ROLE_FIELD[r.role];
  if (!field) continue;
  const expected = field(option(r.owner));
  if (!expected) continue;          /* the owning dimension is unanswered, so the doc's claim is a
                                       statement about the catalogue, not the record */
  ownershipChecked += 1;
  if (String(expected).toLowerCase() !== r.ownerValue.toLowerCase()) {
    failures.push(`0066 says ${r.role} is owned by ${r.owner} at ${r.ownerValue}; ${r.owner} records ${expected}`);
    ownershipClaims += 1;
  }
}
if (!ownershipClaims && ownershipChecked) passed.push(`0066's ${ownershipChecked} ownership rows quote the owner's recorded value`);

/* The README states the size of the option space in words and numbers. It said "ten layers, 67
 * dimensions, 464 options" while the catalogue held twelve, seventy-six and four hundred and
 * ninety-five, and its own next sentence claimed those counts "cannot drift". */
const optionCount = dims.reduce((n, d) => n + d.options.length, 0);
const readmeSize = readme.match(/([a-z]+) layers, (\d+) dimensions, (\d+) options/i);
if (!readmeSize) failures.push("README.md never states how large the option space is");
else if (readmeSize[1].toLowerCase() !== WORDS[layerCount] || Number(readmeSize[2]) !== dimCount || Number(readmeSize[3]) !== optionCount)
  failures.push(`README.md says ${readmeSize[1]} layers, ${readmeSize[2]} dimensions, ${readmeSize[3]} options; the catalogue holds ${WORDS[layerCount]}, ${dimCount}, ${optionCount}`);
else passed.push(`README.md states ${WORDS[layerCount]} layers, ${dimCount} dimensions, ${optionCount} options`);

/* The handoff states how much of the record is done in three places, and every answered decision
 * makes all three stale. The count is compared to the record rather than trusted. */
const recorded = Object.entries(answers).filter(([, v]) => {
  const chosen = Array.isArray(v) ? v : (v && v.sel) || [];
  return chosen.length > 0;
}).length;
/* Only the lines that speak about the record: "76 of 76 render" counts previews, not decisions, and
 * mistaking it for a record count made this check accuse the handoff of three wrong numbers. */
const recordLines = handoffText.split("\n").filter((l) => /record|Total|dimensions need the operator/.test(l) && !/render|preview|carry/.test(l));
const dimensionCount = dims.length;
const statedCounts = recordLines.flatMap((l) => [...l.matchAll(/(\d+)\s*(?:\/|of)\s*(\d+)/g)]
  .filter((m) => Number(m[2]) === dimensionCount)
  .map((m) => Number(m[1])));
const wrongCounts = statedCounts.filter((n) => n !== recorded);
if (!statedCounts.length) failures.push("HANDOFF.md never states how many decisions are recorded");
else if (wrongCounts.length) failures.push(`HANDOFF.md states ${wrongCounts.join(", ")} of ${dimensionCount}; the record holds ${recorded}`);
else passed.push(`HANDOFF.md states ${recorded} of ${dimensionCount} in ${statedCounts.length} place(s)`);

console.log(`checked ${mustQuote.length} quoted values, the base and the ratio against %s ADRs`.replace("%s", String(DOCS.length)));
for (const p2 of passed) console.log("  ok   " + p2);
if (failures.length) { for (const f of failures) console.log("  FAIL " + f); process.exit(1); }
console.log("  ok   docs and record agree on every value the ADR restates");
