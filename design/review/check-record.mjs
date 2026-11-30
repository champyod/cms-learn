/* Checks the record against the floors the operator recorded, so a later answer
 * cannot quietly break one. Run: node design/review/check-record.mjs */
import { readFileSync, existsSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const window = {};
new Function("window", readFileSync(join(here, "catalogue.js"), "utf8"))(window);
const dims = window.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);

const hex = (h) => { const s = h.replace("#", ""); return [0, 2, 4].map((i) => parseInt(s.slice(i, i + 2), 16)); };
const lin = (c) => { const v = c / 255; return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; };
const lum = (h) => { const [r, g, b] = hex(h); return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b); };
const ratio = (a, b) => { const [x, y] = [lum(a), lum(b)].sort((p, q) => q - p); return (x + 0.05) / (y + 0.05); };
const pick = (id) => { const a = answers[id]; if (Array.isArray(a)) return a[0] || ""; return (a && a.sel && a.sel[0]) || ""; };
const option = (id) => { const d = dims.find((x) => x.id === id); const c = pick(id); return d && c ? d.options.find((o) => o.id === c) : undefined; };

const failures = [];
const checks = [];
const fail = (id, text) => failures.push(`${id}: ${text}`);
const pass = (id, text) => checks.push(`${id}: ${text}`);

/* A deferral is a legal answer, but the objective requires it to carry a reason, and answers.json
 * is a map from dimension to option with nowhere to put one. Any dimension answered with an empty
 * list must have a line in deferrals.json, or the deferral is a hole rather than a decision. */
const deferralsPath = join(here, "deferrals.json");
const deferrals = existsSync(deferralsPath) ? JSON.parse(readFileSync(deferralsPath, "utf8")) : {};
for (const [id, value] of Object.entries(answers)) {
  const chosen = Array.isArray(value) ? value : value.sel || [];
  if (chosen.length === 0) {
    const reason = deferrals[id];
    if (!reason || !String(reason).trim()) fail("deferrals", `"${id}" is deferred with no reason in deferrals.json`);
    else pass("deferrals/" + id, "deferred with a recorded reason");
  }
}
const strayDeferrals = Object.keys(deferrals).filter((id) => {
  const v = answers[id];
  const chosen = Array.isArray(v) ? v : (v && v.sel) || [];
  return chosen.length > 0;
});
for (const id of strayDeferrals) fail("deferrals", `"${id}" carries a deferral reason but the dimension is answered`);

for (const [id, value] of Object.entries(answers)) {
  if (!dims.some((d) => d.id === id)) fail("ids", `"${id}" is recorded but no dimension carries it`);
  const chosen = Array.isArray(value) ? value : value.sel || [];
  for (const c of chosen) {
    const d = dims.find((x) => x.id === id);
    if (d && !d.options.some((o) => o.id === c)) fail("ids", `${id} records "${c}", which is not one of its options`);
  }
}
if (!failures.length) pass("ids", `${Object.keys(answers).length} recorded dimensions all exist with valid options`);

/* Deliberate reopenings: a chosen option whose own note says it conflicts with another
 * decision. Reported, not failed — the point is that the build knows which ones are on
 * purpose. */
const reopenings = [];
for (const d of dims) {
  const chosen = pick(d.id);
  if (!chosen) continue;
  const o = d.options.find((x) => x.id === chosen);
  if (o && o.flag) reopenings.push(`${d.id} → ${chosen}: ${o.flag}`);
}

/* Conflicts the operator accepted, written down beside the answers. Each entry must name a
 * dimension that exists and that is recorded — an accepted conflict about nothing is worse
 * than none written. */
const conflictsPath = join(here, "conflicts.json");
const conflicts = existsSync(conflictsPath) ? JSON.parse(readFileSync(conflictsPath, "utf8")) : {};
for (const [dimension, entries] of Object.entries(conflicts)) {
  const d = dims.find((x) => x.id === dimension);
  if (!d) { fail("conflicts", `"${dimension}" is not a dimension`); continue; }
  if (!pick(dimension)) { fail("conflicts", `"${dimension}" has an accepted conflict but no answer`); continue; }
  if (!Array.isArray(entries) || entries.some((e) => !e.reopens || !e.accepted)) {
    fail("conflicts", `"${dimension}" needs a reopens and an accepted sentence per entry`);
    continue;
  }
  pass("conflicts/" + dimension, `${entries.length} accepted conflict(s) written down`);
}

const FLOOR = pick("contrast") === "aaa" ? { text: 7, large: 4.5 } : { text: 4.5, large: 3 };
const ground = option("ground");
const accent = option("accent");
if (ground && accent) {
  const r = ratio(ground.demo.ink, ground.demo.bg);
  r >= FLOOR.text ? pass("dark/ink", `${r.toFixed(2)}:1 against the ${FLOOR.text}:1 floor`) : fail("dark/ink", `${r.toFixed(2)}:1 is under ${FLOOR.text}:1`);
  const mutedAnswer = option("muted-tone");
  const mutedValue = (mutedAnswer && mutedAnswer.demo && mutedAnswer.demo.muted) || ground.demo.muted;
  const mutedFloor = (mutedAnswer && mutedAnswer.demo && Number(mutedAnswer.demo.floor)) || FLOOR.text;
  const rm = ratio(mutedValue, ground.demo.bg);
  rm >= mutedFloor
    ? pass("dark/muted", `${mutedValue} ${rm.toFixed(2)}:1 against its ${mutedFloor}:1 floor`)
    : fail("dark/muted", `${mutedValue} ${rm.toFixed(2)}:1 is under ${mutedFloor}:1${mutedAnswer ? "" : " (muted-tone unanswered: the recorded tone breaks the recorded floor)"}`);
  const ra = ratio(accent.demo.bg, ground.demo.bg);
  ra >= FLOOR.text ? pass("dark/accent", `${ra.toFixed(2)}:1`) : fail("dark/accent", `${ra.toFixed(2)}:1 is under ${FLOOR.text}:1 where the accent carries text`);
}
const light = option("light-set");
if (light && light.demo && light.demo.light) {
  const l = light.demo.light;
  const r = ratio(l.ink, l.bg);
  r >= FLOOR.text ? pass("light/ink", `${r.toFixed(2)}:1`) : fail("light/ink", `${r.toFixed(2)}:1 is under ${FLOOR.text}:1`);
  const ra = ratio(l.acc, l.bg);
  ra >= FLOOR.text ? pass("light/accent", `${ra.toFixed(2)}:1`) : fail("light/accent", `${ra.toFixed(2)}:1 is under ${FLOOR.text}:1 where the accent carries text`);
  if (l.status) {
    const worst = Math.min(...l.status.map((c) => ratio(c, l.bg)));
    worst >= FLOOR.text ? pass("light/status", `worst status hue ${worst.toFixed(2)}:1`) : fail("light/status", `worst status hue ${worst.toFixed(2)}:1 is under ${FLOOR.text}:1`);
  }
}

const ratioScale = { "1.125": 1.125, "1.2": 1.2, "1.25": 1.25, "1.333": 1.333, "1.414": 1.414, "1.5": 1.5, "1.618": 1.618 }[pick("scale")];
const base = Number(pick("base-size"));
if (ratioScale && base) {
  const smallest = base / ratioScale;
  smallest >= 11 ? pass("type/step", `smallest step ${smallest.toFixed(1)}px`) : fail("type/step", `smallest step ${smallest.toFixed(1)}px is under 11px`);
}

console.log(`checked ${Object.keys(answers).length} recorded dimensions against the ${FLOOR.text}:1 floor`);
for (const c of checks) console.log(`  ok   ${c}`);
for (const f of failures) console.log(`  FAIL ${f}`);
console.log(`deliberate reopenings on record: ${reopenings.length}`);
for (const r of reopenings) console.log(`  · ${r}`);
console.log(failures.length ? `${failures.length} failure(s)` : "record is consistent with its own floors");
process.exit(failures.length ? 1 : 0);
