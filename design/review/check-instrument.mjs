/* The instrument must not hold a second source of truth.
 *
 * The product page under review takes its ground, ink, accent, type roles and spacing from the record
 * at render time. If index.html also names a palette or a size as a default, the two can disagree and
 * a reader copying the stylesheet gets the superseded one — which is exactly what happened: the
 * stylesheet shipped the olive ground, the lime accent and a 14 px body after the record had replaced
 * all three.
 *
 * Run: node design/review/check-instrument.mjs
 */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const html = readFileSync(join(here, "index.html"), "utf8");

const block = html.match(/\.pp \{[^}]*\}/);
if (!block) {
  console.log("  FAIL index.html has no .pp rule");
  process.exit(1);
}
const body = block[0];
const problems = [];
/* A declared value must be a reference to the record, not a literal. Testing for the reference is
 * what catches the literal: an absent `var(--…)` is the defect. */
for (const prop of ["background", "color", "font-family", "font-size"]) {
  if (!new RegExp(`${prop}:\\s*var\\(`).test(body)) problems.push(`.pp declares ${prop} without a value from the record`);
}
/* The superseded palette, named so a copy-paste of it fails rather than renders. */
const superseded = /#0f110c|#9ae600|#e4ead6|#232a1c/i;
if (superseded.test(body)) problems.push(".pp still names the superseded palette");

for (const p of problems) console.log(`  ${p}`);
console.log(problems.length ? `\n${problems.length} problem(s) in the product page's defaults` : "\nthe product page names no palette, family or size of its own");
process.exit(problems.length ? 1 : 0);
