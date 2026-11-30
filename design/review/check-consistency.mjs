/* The record states some roles more than once — a ground, an ink, an accent — because each
 * dimension that needed to show something showed its own values. Where two dimensions restate
 * the same role with different values, a build reading the record gets two answers and has to
 * guess. This reports those, and nothing else: it never picks a winner.
 * Run: node design/review/check-consistency.mjs */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const window = {};
new Function("window", readFileSync(join(here, "catalogue.js"), "utf8"))(window);
const dims = window.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const pick = (id) => { const a = answers[id]; return Array.isArray(a) ? a[0] || "" : (a && a.sel && a.sel[0]) || ""; };
const chosen = (id) => { const d = dims.find((x) => x.id === id); const c = pick(id); return d && c ? d.options.find((o) => o.id === c) : undefined; };

/* Every place a role is stated, as [role, dimension, value]. A role stated once is not a
 * conflict; a role stated twice with different values is. */
const statements = [];
const ground = chosen("ground");
if (ground) { statements.push(["dark ground", "ground", ground.demo.bg], ["dark ink", "ground", ground.demo.ink], ["muted ink", "ground", ground.demo.muted]); }
const accent = chosen("accent");
if (accent) statements.push(["accent", "accent", accent.demo.bg], ["accent label", "accent", accent.demo.on]);
const scheme = chosen("scheme");
if (scheme) {
  statements.push(["dark ground", "scheme", scheme.demo.dark.bg], ["dark ink", "scheme", scheme.demo.dark.ink], ["accent", "scheme", scheme.demo.dark.acc]);
  statements.push(["light ground", "scheme", scheme.demo.light.bg], ["light ink", "scheme", scheme.demo.light.ink], ["light accent", "scheme", scheme.demo.light.acc]);
}
/* The split muted-tone answer offers a quiet rule colour; the surface ramp owns every border tone,
 * so if both are answered the ramp's value wins and the split's rule is a demonstration. */
const mutedTone = chosen("muted-tone");
if (mutedTone && mutedTone.demo && mutedTone.demo.rule) statements.push(["border tone", "muted-tone", mutedTone.demo.rule]);
const rampDim = chosen("surface-ramp");
if (rampDim && rampDim.demo && rampDim.demo.borderStrong) statements.push(["border tone", "surface-ramp", rampDim.demo.borderStrong]);

const radiusDim = chosen("radius");
if (radiusDim) statements.push(["corner radius", "radius", `${pick("radius")}px`]);
const elev = chosen("elevation");
if (elev && elev.demo && Number.isFinite(Number(elev.demo.radius))) statements.push(["corner radius", "elevation", `${elev.demo.radius}px`]);
const lightSet = chosen("light-set");
if (lightSet) statements.push(["light ground", "light-set", lightSet.demo.light.bg], ["light ink", "light-set", lightSet.demo.light.ink], ["light accent", "light-set", lightSet.demo.light.acc]);

const byRole = new Map();
for (const [role, dim, value] of statements) {
  if (!byRole.has(role)) byRole.set(role, []);
  byRole.get(role).push({ dim, value });
}

/* Which dimension owns a role. A dimension whose whole subject is one role owns it; a
 * dimension that only had to show something to make its point does not. This is read off the
 * catalogue, not chosen: the ground dimension is titled "The ground" and its scope is the base
 * surface, and the light-set dimension exists only because the pair could not author the light
 * face. The generator already follows this rule; the point of stating it is that a later reader
 * cannot mistake a demonstration value for a decision. */
const OWNER = {
  "dark ground": "ground",
  "dark ink": "ground",
  "muted ink": "ground",
  accent: "accent",
  "accent label": "accent",
  "light ground": "light-set",
  "light ink": "light-set",
  "light accent": "light-set",
  "corner radius": "radius",
  "border tone": "surface-ramp",
};

const conflicts = [];
for (const [role, entries] of byRole) {
  const values = new Set(entries.map((e) => String(e.value).toLowerCase()));
  if (values.size > 1) conflicts.push({ role, entries });
}

console.log(`roles stated more than once: ${[...byRole.values()].filter((e) => e.length > 1).length}`);
for (const c of conflicts) {
  console.log(`  CONFLICT ${c.role}: ${c.entries.map((e) => `${e.dim}=${e.value}`).join(", ")}`);
}
let unresolved = 0;
for (const c of conflicts) {
  const owner = OWNER[c.role];
  const byOwner = owner ? c.entries.find((e) => e.dim === owner) : undefined;
  if (byOwner) {
    const others = c.entries.filter((e) => e.dim !== owner).map((e) => `${e.dim}=${e.value}`).join(", ");
    console.log(`  resolved by ownership: ${c.role} → ${owner}=${byOwner.value} (demonstrated as ${others})`);
  } else {
    unresolved += 1;
    console.log(`  UNRESOLVED ${c.role}: ${c.entries.map((e) => `${e.dim}=${e.value}`).join(", ")}`);
  }
}
if (!conflicts.length) console.log("  ok   every role restated by two dimensions agrees");
console.log(unresolved ? `\n${unresolved} role(s) stated two ways with no owner — the record cannot answer which` : "\nevery role restated twice resolves to the dimension that owns it");
process.exit(unresolved ? 1 : 0);
