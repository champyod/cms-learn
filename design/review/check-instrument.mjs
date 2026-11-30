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

/* One bar, two previews. nav-ia's three-link bar and header-info's set-links-search both draw the
 * header the record decided, so they must name the same destinations; they did not once, and the
 * instrument showed two different bars for one decision. */
const source = readFileSync(join(here, "review.js"), "utf8");
const LINKWORDS = ["Curriculum", "Tasks", "Progress", "Profile", "Hints", "Topics", "Tracks"];
const linksIn = (literal) => LINKWORDS.filter((w) => new RegExp(`<span>${w}</span>`).test(literal));
/* The first `three:` in the file belongs to the text-size preview, so the nav bar is taken from
 * inside the nav-ia renderer, not from anywhere in the file. */
const navStart = source.indexOf('"nav-ia": (optId)');
const navEnd = source.indexOf("\n  };", navStart);
const navBody = navStart === -1 ? "" : source.slice(navStart, navEnd === -1 ? navStart + 2000 : navEnd);
const navBar = navBody.match(/three: `(.+?)`/);
const headerBar = source.match(/"set-links-search": `(.+?)`/);
if (!navBar || !headerBar) problems.push("cannot find both header bars in review.js");
else {
  const nav = linksIn(navBar[1]).sort();
  const header = linksIn(headerBar[1]).sort();
  if (nav.join("|") !== header.join("|")) problems.push(`nav-ia draws [${nav.join(", ")}] and header-info draws [${header.join(", ")}] for the same bar`);
}

for (const p of problems) console.log(`  ${p}`);
console.log(problems.length ? `\n${problems.length} problem(s) in the product page's defaults` : "\nthe product page names no palette, family or size of its own");
process.exit(problems.length ? 1 : 0);
