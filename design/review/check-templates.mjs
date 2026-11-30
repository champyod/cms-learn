/* Do the page templates match what the record has decided?
 *
 * The record is the source of truth; the templates are the product that has to follow it. This checks
 * the decisions that change a template's structure — not its colours, which come from tokens — and
 * reports each one as matching, or as a divergence naming the file and the dimension.
 *
 * Run: node design/review/check-templates.mjs
 */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, "..", "..");
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const pick = (id) => { const a = answers[id]; return Array.isArray(a) ? a[0] || "" : (a && a.sel && a.sel[0]) || ""; };
const page = (file) => { try { return readFileSync(join(root, "design/pages", file), "utf8"); } catch { return ""; } };

/* One row per decision that changes a template's structure. `present` is the evidence the template
 * already implements it; `absent` is empty when only the presence matters. */
const CHECKS = [
  { dim: "header-info", file: "layout.tsx", want: "set-links-search", present: /type="search"|placeholder=.*(ค้นหา|ِsearch)/i, what: "a search field in the header" },
  /* All three, not one of three: the record says Curriculum, Tasks and Progress, and a check that
   * accepts any one of them reports a false green. */
  /* Quoted slot keys, not bare prefixes: `nav.progressOmitted` contains `nav.progress`, so a plant
   * that renames the key satisfied a prefix test and the check reported a divergence as a match. */
  { dim: "nav-ia", file: "layout.tsx", want: "three", present: /"nav\.curriculum"/, also: [/"nav\.tasks"/, /"nav\.progress"/], what: "Curriculum, Tasks and Progress links" },
  { dim: "task-list", file: "tasks.tsx", want: "table", present: /<table|role="table"/, what: "a table for the bank" },
  { dim: "shell", file: "task.tsx", want: "split", present: /grid-cols-2|lg:grid/, what: "statement and editor side by side" },
  { dim: "home", file: "home.tsx", want: "map", present: /tracks|stages/, what: "the track map" },
  { dim: "nav-ia", file: "layout.tsx", want: "three", present: /dropdown dropdown-end/, what: "an account menu rather than a sign-in button" },
];

let diverged = 0;
for (const c of CHECKS) {
  const chosen = pick(c.dim);
  if (!chosen) { console.log(`  skip ${c.dim}: unanswered`); continue; }
  if (chosen !== c.want) { console.log(`  skip ${c.dim}: chosen "${chosen}", check written for "${c.want}"`); continue; }
  const text = page(c.file);
  const ok = c.present.test(text) && (c.also || []).every((r) => r.test(text));
  if (!ok) diverged += 1;
  console.log(`  ${ok ? "ok  " : "DIFF"} ${c.dim.padEnd(12)} ${c.file.padEnd(11)} ${c.what}`);
}
console.log(diverged ? `\n${diverged} template divergence(s): the record has decided, the template has not followed` : "\ntemplates follow every decided structure");
process.exit(diverged ? 1 : 0);
