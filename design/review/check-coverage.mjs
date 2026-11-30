/* Can a build session answer every visual question the templates raise?
 *
 * Reads the classes the page templates actually use, groups them into families, and asks
 * whether the dimension that owns each family has been answered. A family whose owner is
 * unanswered is a question a build session would have to ask, and is reported as one.
 *
 * Run: node design/review/check-coverage.mjs
 */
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
const answered = (ids) => ids.every((id) => pick(id) !== "");

const pageDir = join(root, "design/pages");
const files = readdirSync(pageDir).filter((f) => f.endsWith(".tsx"));
const classes = [];
for (const f of files) {
  const text = readFileSync(join(pageDir, f), "utf8");
  for (const m of text.matchAll(/className="([^"]*)"/g)) classes.push(...m[1].split(/\s+/).filter(Boolean));
}

/* Which dimensions own each family of classes. A family may need more than one dimension to
 * be answered, and the answer is only sufficient when every owner is recorded. */
const FAMILIES = [
  { name: "type", test: /^(text-\d|text-(xs|sm|base|lg|xl)|font-|leading-|tracking-|uppercase|italic)/, owners: ["pairing", "latin-face", "thai-face", "scale", "base-size"] },
  { name: "colour", test: /^(bg-|text-(primary|secondary|accent|success|warning|error|info|base)|border-(primary|accent|base))/, owners: ["ground", "accent", "surface-ramp", "status-hues"] },
  { name: "spacing", test: /^(p-|px-|py-|pt-|pb-|m-|mx-|my-|mt-|mb-|gap-|space-)/, owners: ["spacing", "density"] },
  { name: "corner", test: /^rounded/, owners: ["radius"] },
  { name: "depth", test: /^shadow/, owners: ["elevation"] },
  { name: "texture", test: /^(backdrop|bg-gradient|noise|texture)/, owners: ["texture"] },
  { name: "controls", test: /^(btn|input|form-control|label|select|checkbox|toggle|radio|textarea|badge)/, owners: ["button-prominence", "button-form", "input", "selection"] },
  { name: "link", test: /^(link|link-hover)/, owners: ["button-prominence"] },
  { name: "viewport", test: /^(min-h-dvh|min-h-screen|max-h-)/, owners: ["shell", "width"] },
  { name: "popover", test: /^(dropdown|popover|tooltip)/, owners: ["button-prominence", "selection"] },
  { name: "layer", test: /^z-/, owners: ["elevation"] },
  { name: "prose", test: /^(prose|whitespace-|break-)/, owners: ["statement-mode", "measure"] },
  { name: "overflow", test: /^(overflow-)/, owners: ["shell", "width"] },
  { name: "layout", test: /^(grid|flex|block|inline|contents|hidden|w-|max-w|h-|items-|justify-|col-|row-)/, owners: ["shell", "width", "grid"] },
  { name: "interaction", test: /^(cursor-|transition|duration-|ease-|hover:|active:|focus:)/, owners: ["motion-level", "motion-timing"] },
  { name: "rank", test: /^opacity/, owners: ["hierarchy"] },
  { name: "align", test: /^(text-(left|right|center|start|end)|items-|justify-|self-|place-)/, owners: ["grid"] },
  { name: "offset", test: /^(ms-|me-|my-|mx-|inset-|top-|left-|right-|bottom-)/, owners: ["spacing"] },
  { name: "states", test: /^(loading|skeleton|alert|toast|modal|empty)/, owners: ["loading", "error", "empty"] },
  /* A card is a panel, and what a panel looks like is its surface, its depth and its corner.
   * daisyUI supplies the class; the record supplies the three decisions behind it. */
  { name: "panel", test: /^(card|divider|collapse|drawer|tab|menu|navbar)/, owners: ["surface-ramp", "elevation", "radius"] },
  { name: "rule", test: /^(border(?!-base-300$)|border-(base|primary|accent|info|success|warning|error))/, owners: ["ground", "surface-ramp"] },
];

/* A variant prefix (`sm:`, `hover:`, `dark:`) says when a class applies, not what it styles, so
 * it is stripped before the family is matched. Alignment and margin utilities belong to layout and
 * spacing, which keeps the audit from reporting a gap where there is only a prefix. */
/* A variant can be a word or a bracketed selector, and either can stack, so both are stripped before
 * the family is matched. A table's striped rows arrive as `[&_tr:nth-child(even)]:bg-base-200`. */
const bare = (c) => c.replace(/^(\[[^\]]+\]|[a-z]+):/, "");
const seen = new Map();
for (const c of classes) {
  const fam = FAMILIES.find((f) => f.test.test(bare(c)));
  const key = fam ? fam.name : "(unmapped)";
  if (!seen.has(key)) seen.set(key, { fam, count: 0, examples: [] });
  const rec = seen.get(key);
  rec.count += 1;
  if (rec.examples.length < 3) rec.examples.push(c);
}

const blocked = [];
console.log(`read ${classes.length} classes in ${files.length} templates, ${seen.size} families`);
for (const [name, { fam, count, examples }] of seen) {
  if (!fam) { blocked.push({ name, why: "no dimension owns it", examples }); continue; }
  const open = fam.owners.filter((id) => pick(id) === "");
  if (open.length) blocked.push({ name, why: `open: ${open.join(", ")}`, examples });
  else console.log(`  ok   ${name.padEnd(9)} ${String(count).padStart(3)} classes → ${fam.owners.join(", ")}`);
}
for (const b of blocked) console.log(`  OPEN ${b.name.padEnd(9)} → ${b.why}  (e.g. ${b.examples.join(", ")})`);
console.log(blocked.length ? `\n${blocked.length} famil${blocked.length === 1 ? "y" : "ies"} a build session would have to ask about` : "\nevery class the templates use is answered by the record");
process.exit(blocked.length ? 1 : 0);
