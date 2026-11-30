/* Reads the record and prints the tokens it can derive, plus every role it cannot.
 * Run with: bun design/review/gen-tokens.mjs [out.css]
 * It never writes web/tokens.css itself: the rebuild is a reviewed step, and this
 * file exists to prove the record can produce it. */
import { readFileSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));

const allowInvalid = process.argv.includes("--allow-invalid");
const check = spawnSync(process.execPath, [join(here, "check-record.mjs")], { encoding: "utf8" });
if (check.status !== 0 && !allowInvalid) {
  process.stdout.write(check.stdout || "");
  console.error("refusing to derive tokens: the record breaks one of its own floors.");
  console.error("settle the conflict, or pass --allow-invalid to look at the output anyway.");
  process.exit(1);
}
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const source = readFileSync(join(here, "catalogue.js"), "utf8");
const window = {};
new Function("window", source)(window);
const dims = window.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);
const find = (id) => dims.find((d) => d.id === id);
const pick = (id) => {
  const a = answers[id];
  if (Array.isArray(a)) return a[0] || "";
  return (a && a.sel && a.sel[0]) || "";
};
const option = (id) => {
  const d = find(id);
  const chosen = pick(id);
  return d && chosen ? d.options.find((o) => o.id === chosen) : undefined;
};

const RATIO = { "1.125": 1.125, "1.2": 1.2, "1.25": 1.25, "1.333": 1.333, "1.414": 1.414, "1.5": 1.5, "1.618": 1.618 }[pick("scale")];
const BASE = Number(pick("base-size")) || 16;

const lightSet = option("light-set");
const ground = option("ground");
const accent = option("accent");
const status = option("status");
const light = option("scheme");
const measure = option("measure");
const radius = option("radius");
const spacing = option("spacing");

const unresolved = [];
const lines = [];

/* The muted tone may be moved by its own decision, so the ground supplies the value unless the
 * muted-tone answer has superseded it. */
const mutedTone = option("muted-tone");
const mutedValue = (mutedTone && mutedTone.demo && mutedTone.demo.muted) || (ground && ground.demo ? ground.demo.muted : undefined);
if (ground && ground.demo) {
  lines.push(`  --bg: ${ground.demo.bg};`, `  --text: ${ground.demo.ink};`, `  --muted: ${mutedValue};`, `  --border: ${ground.demo.line};`);
} else unresolved.push("dark ground, muted ink and border tone (ground)");

if (accent && accent.demo) {
  lines.push(`  --accent: ${accent.demo.bg};`, `  --accent-ink: ${accent.demo.on};`);
} else unresolved.push("accent and its label colour (accent)");

/* The status decision is a rule and carries no hues; status-hues owns them. */
const statusHues = option("status-hues");
if (statusHues && statusHues.demo && statusHues.demo.colors) {
  const [ok, warn, bad, info] = statusHues.demo.colors;
  lines.push(`  --ok: ${ok};`, `  --warn: ${warn};`, `  --bad: ${bad};`, `  --info: ${info};`);
} else if (status && status.demo && status.demo.colors) {
  const [ok, warn, bad, info] = status.demo.colors;
  lines.push(`  --ok: ${ok};`, `  --warn: ${warn};`, `  --bad: ${bad};`, `  --info: ${info};`);
} else unresolved.push("status hues (status)");

if (lightSet && lightSet.demo && lightSet.demo.light) {
  const l = lightSet.demo.light;
  lines.push("", "  /* light face, derived for its own ground */", `  --light-bg: ${l.bg};`, `  --light-text: ${l.ink};`, `  --light-accent: ${l.acc};`, `  --light-accent-ink: ${l.inkOn};`);
  if (l.status) lines.push(`  --light-ok: ${l.status[0]};`, `  --light-warn: ${l.status[1]};`, `  --light-bad: ${l.status[2]};`, `  --light-info: ${l.status[3]};`);
} else unresolved.push("light face values (light-set)");

if (RATIO) {
  const step = (n) => `${+(BASE * RATIO ** n).toFixed(1)}px`;
  lines.push("", "  /* type scale from the recorded ratio */", `  --font-size: ${BASE}px;`, `  --font-size-sm: ${step(-1)};`, `  --font-size-lg: ${step(1)};`, `  --font-size-xl: ${step(3)};`);
} else unresolved.push("type scale sizes (scale)");

const latin = option("latin-face");
const thai = option("thai-face");
const display = option("display-face");
if (latin && thai) {
  const latinName = latin.name.replace(/ \(.*\)$/, "");
  const thaiName = thai.name;
  lines.push("", `  --font-text: "${latinName}", "${thaiName}", sans-serif;`);
} else unresolved.push("font stacks (latin-face, thai-face)");

/* The surface ramp: five names web/app.css consumes and the record never stated. */
const ramp = option("surface-ramp");
if (ramp && ramp.demo) {
  const d = ramp.demo;
  lines.push("", "  /* the surface ramp, on the recorded ground */");
  if (d.surface) lines.push(`  --surface: ${d.surface};`);
  if (d.surface2) lines.push(`  --surface-2: ${d.surface2};`);
  if (d.surface3) lines.push(`  --surface-3: ${d.surface3};`);
  if (d.borderStrong) lines.push(`  --border-strong: ${d.borderStrong};`);
  if (d.faint) lines.push(`  --faint: ${d.faint};`);
}

/* The code family the pairing created; font-mono is the shipped name for the same role. */
const codeFamily = option("code-family");
if (codeFamily && codeFamily.demo && codeFamily.demo.stack) {
  lines.push(`  --font-mono: ${codeFamily.demo.stack};`);
}

if (measure) {
  const ch = Number(measure.demo && measure.demo.ch);
  lines.push(`  --measure: ${Number.isFinite(ch) && ch < 110 ? `${ch}ch` : "none"};`);
}

/* Roles the record adds that the shipped token file could not reuse. */
const displayFace = option("display-face");
const codeFace = option("code-face");
const pairing = option("pairing");
if (displayFace && String(displayFace.name).toLowerCase().includes("serif")) {
  lines.push(`  --font-display: ${displayFace.demo.title};`);
}
/* The role the three-family answer created is `code-family` (73); `web/app.css` calls the same role
 * `--font-mono`, so that is the name it is written under. Emitting both would be two names for one
 * value, which is the duplicate this generator already exists to prevent. */
if (codeFace && pairing && !option("code-family")) {
  lines.push("", "  /* the code family is unnamed in the record; this is the shipped face */", '  --font-mono: "Arundina Sans Mono", ui-monospace, SFMono-Regular, "JetBrains Mono", Menlo, monospace;');
}
if (pick("density")) {
  lines.push("", "  /* two density regimes on the 4 px base */", "  --density-list: 8px;", "  --density-statement: 16px;");
}
if (pick("breakpoint")) {
  lines.push(`  --collapse-at: ${option("breakpoint") && option("breakpoint").demo ? option("breakpoint").demo.at + "px" : "720px"};`);
}
else unresolved.push("prose measure (measure)");

if (spacing) {
  const unit = Number(pick("spacing"));
  lines.push(`  --space: ${unit}px;`);
  /* The shipped scale is 1, 2, 3, 4, 6 and 8 units, which is the 34 -> 40 mapping
   * web/tokens.css already carries; it is derived, not copied. */
  const steps = [1, 2, 3, 4, 6, 8];
  steps.forEach((n, i) => lines.push(`  --s-${i + 1}: ${n * unit}px;`));
}

/* The Thai rules survive ADR 0002 §1, so the line-heights and the Latin tracking are
 * recorded even though the type layer's other values are new. */
lines.push("", "  /* the Thai rules from ADR 0002, kept by ADR 0065 */", "  --lh: 1.7;", "  --lh-tight: 1.5;", "  --tracking-label: 0.08em;");
if (RATIO && BASE) lines.push(`  --font-size-xs: ${+(BASE / RATIO).toFixed(1)}px;`);
else unresolved.push("spacing base (spacing)");

if (pick("radius") === "mixed") unresolved.push("corner radius per role (radius = mixed: four names, a schema decision)");
else if (radius) lines.push(`  --radius: ${pick("radius") === "pill" ? "999px" : `${pick("radius")}px`};`);

/* The border weight belongs to the elevation decision: every one of its options states a width,
 * and the radius decision states only the corner. */
const elev = option("elevation");
if (elev && elev.demo && Number.isFinite(Number(elev.demo.border)) && pick("radius")) {
  lines.push(`  --border-w: ${Number(elev.demo.border)}px;`);
}
else unresolved.push("corner radius (radius)");

unresolved.push("elevation, texture (their own decisions)", "component shapes, states, motion, access and information layers");

const css = `/* Derived from design/review/answers.json by gen-tokens.mjs.\n * Not a replacement for web/tokens.css: this is what the record can produce today. */\n:root {\n${lines.join("\n")}\n}\n`;
const out = process.argv.slice(2).find((a) => !a.startsWith("--"));
if (out === "-") {
  console.error("refusing to write to a file literally named \"-\": pass a real path, or omit it to print only.");
  process.exit(2);
}
if (out) writeFileSync(out, css);

console.log(`answered ${Object.keys(answers).length} of ${dims.length} dimensions`);
console.log(`derived ${lines.filter((l) => l.includes(":")).length} declarations`);
console.log("unresolved:");
for (const u of unresolved) console.log(`  - ${u}`);
if (out) console.log(`written to ${out}`);
