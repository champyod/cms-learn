/* The catalogue's own integrity.
 *
 * Every option must carry the design-theory reason it wins or loses — that is the track's third rule,
 * and an option without one would be asked with no rationale stated. This also catches a copy-paste
 * that leaves two dimensions sharing an id, or a dimension with a single option (an option space of
 * one is not a question).
 *
 * Run: bun design/review/check-catalogue.mjs
 */
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const window = {};
new Function("window", readFileSync(join(here, "catalogue.js"), "utf8"))(window);
const layers = window.DESIGN_CATALOGUE.layers;
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));

const problems = [];
const dimensionIds = new Set();
let dimensions = 0;
let options = 0;

for (const layer of layers) {
  for (const d of layer.dimensions) {
    dimensions += 1;
    if (dimensionIds.has(d.id)) problems.push(`duplicate dimension id "${d.id}"`);
    dimensionIds.add(d.id);
    if (!d.question || !d.question.trim()) problems.push(`${d.id}: no question`);
    /* The protocol states the context before the question, and `current` is that context: what the
     * product does today. A dimension without it asks the operator to weigh options against nothing. */
    if (!d.why || !d.why.trim()) problems.push(`${d.id}: no context (why)`);
    if (!d.current || !d.current.trim()) problems.push(`${d.id}: no current-state line`);
    /* A dimension the operator has settled in their own words may hold one option: the record then says
     * what was chosen, not what could have been. An open dimension still needs a real choice. */
    const isRecorded = Array.isArray(answers[d.id]) && answers[d.id].length > 0;
    if (!Array.isArray(d.options) || d.options.length < (isRecorded ? 1 : 2)) problems.push(`${d.id}: fewer than two options`);
    const optionIds = new Set();
    for (const o of d.options || []) {
      options += 1;
      if (optionIds.has(o.id)) problems.push(`${d.id}: duplicate option "${o.id}"`);
      optionIds.add(o.id);
      if (!o.name) problems.push(`${d.id}/${o.id}: no name`);
      if (!o.theory || !o.theory.trim()) problems.push(`${d.id}/${o.id}: no design-theory reason`);
    }
  }
}

console.log(`${layers.length} layers · ${dimensions} dimensions · ${options} options`);
for (const p of problems.slice(0, 12)) console.log(`  ${p}`);
if (problems.length > 12) console.log(`  … and ${problems.length - 12} more`);
console.log(problems.length ? `\n${problems.length} problem(s)` : "\ncatalogue is structurally complete");
process.exit(problems.length ? 1 : 0);
