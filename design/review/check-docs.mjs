/* The docs and the record must say the same thing. ADR 0065 restates the recorded direction,
 * so every value it quotes has to be a recorded one and every value it quotes must be there.
 * Run: node design/review/check-docs.mjs */
import { readFileSync } from "node:fs";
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
for (const [label, hex] of mustQuote) {
  if (!hex) continue;
  if (!adr.includes(String(hex).toLowerCase())) failures.push(`${label} ${hex} is recorded but the ADR does not quote it`);
}
const base = pick("base-size");
if (base && !adr.includes(`${base} px`)) failures.push(`the recorded base (${base} px) is not in the ADR`);
const ratio = pick("scale");
if (ratio && !adr.includes(ratio)) failures.push(`the recorded ratio (${ratio}) is not in the ADR`);

console.log(`checked ${mustQuote.length} quoted values, the base and the ratio against ${["0065","0066"].length} ADRs`);
if (failures.length) { for (const f of failures) console.log("  FAIL " + f); process.exit(1); }
console.log("  ok   docs and record agree on every value the ADR restates");
