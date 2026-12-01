/* Prove each check can fail.
 *
 * The repo's own rule: a green gate with no falsification run is half the evidence. This plants one
 * defect per check, on a copy of the tree, and asserts the check goes red for that reason.
 *
 * Run: bun design/review/falsify.mjs
 */
import { cpSync, mkdtempSync, readFileSync, rmSync, writeFileSync, existsSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpdir } from "node:os";

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, "..", "..");

const run = (dir, script, args = []) => spawnSync(process.execPath, [join(dir, "design/review", script), ...args], { encoding: "utf8" });

/* A plant that depends on which dimensions are still open has to ask the copy it is editing. */
const catalogueDims = (dir) => {
  const w = {};
  new Function("window", readFileSync(join(dir, "design/review/catalogue.js"), "utf8"))(w);
  return w.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);
};

const CASES = [
  {
    name: "record: an id that is not a dimension",
    script: "check-record.mjs",
    plant(dir) {
      const p = join(dir, "design/review/answers.json");
      const a = JSON.parse(readFileSync(p, "utf8"));
      a["no-such-dimension"] = ["whatever"];
      writeFileSync(p, JSON.stringify(a, null, 2));
    },
    expect: /is recorded but no dimension carries it/,
  },
  {
    name: "record: a fields answer holding an id that is not an option",
    script: "check-record.mjs",
    plant(dir) {
      /* Fields decisions answer with a set, and the record's shape allows several ids. Nothing tested
       * an invalid id inside such a set until this plant. */
      const p = join(dir, "design/review/answers.json");
      const a = JSON.parse(readFileSync(p, "utf8"));
      a["task-card"] = ["title", "not-an-option"];
      writeFileSync(p, JSON.stringify(a, null, 2));
    },
    expect: /not-an-option.*is not one of its options/,
  },
  {
    name: "record: a deferral with no reason",
    script: "check-record.mjs",
    plant(dir) {
      const p = join(dir, "design/review/answers.json");
      const a = JSON.parse(readFileSync(p, "utf8"));
      a.radius = [];
      writeFileSync(p, JSON.stringify(a, null, 2));
    },
    expect: /deferred with no reason/,
  },
  {
    name: "docs: an ADR that quotes the wrong value",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "docs/decisions/0065-the-visual-direction-comes-from-the-record.md");
      writeFileSync(p, readFileSync(p, "utf8").replace("#141210", "#101010"));
    },
    expect: /quotes .*the record does not hold|does not quote the recorded value/,
  },
  {
    name: "docs: a superseded ADR with no pointer to its successor",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "docs/decisions/0002-theme-and-auth.md");
      writeFileSync(p, readFileSync(p, "utf8").replace("; §1 superseded by ADR 0065 (the visual direction comes from the record)", ""));
    },
    expect: /does not say it is superseded by 0065/,
  },
  {
    name: "tokens: a generator that drops a value the record holds",
    script: "check-tokens.mjs",
    plant(dir) {
      const p = join(dir, "design/review/gen-tokens.mjs");
      writeFileSync(p, readFileSync(p, "utf8").replace("--accent:", "--accent-renamed:"));
    },
    expect: /accent/, // the round-trip or the write check must notice
  },
  {
    name: "templates: a bar missing the Progress link the record names",
    script: "check-templates.mjs",
    plant(dir) {
      const p = join(dir, "design/pages/layout.tsx");
      writeFileSync(p, readFileSync(p, "utf8").replace(/nav\.progress/g, "nav.progressOmitted"));
    },
    expect: /nav-ia/,
  },
  {
    name: "consistency: a restated role with no owner",
    script: "check-consistency.mjs",
    plant(dir) {
      /* Removing the owner is the defect the ownership table prevents: without it the same role
       * arrives with two values and nothing says which is the decision. */
      const p = join(dir, "design/review/check-consistency.mjs");
      const text = readFileSync(p, "utf8").replace(/  "dark ground": "ground",\n/, "");
      writeFileSync(p, text);
    },
    expect: /UNRESOLVED  ?dark ground/,
  },
  {
    name: "tokens: a generator that emits the same name twice",
    script: "check-tokens.mjs",
    plant(dir) {
      const p = join(dir, "design/review/gen-tokens.mjs");
      writeFileSync(p, readFileSync(p, "utf8").replace('lines.push(`  --font-size-xs:', 'lines.push(`  --space: 4px;`, `  --font-size-xs:'));
    },
    expect: /duplicate name|round-trip/,
  },
  {
    name: "instrument: the two header previews naming different links",
    script: "check-instrument.mjs",
    plant(dir) {
      const p = join(dir, "design/review/review.js");
      writeFileSync(p, readFileSync(p, "utf8").replace("three: `<div class=\"sh-bar\"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Progress</span>", "three: `<div class=\"sh-bar\"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Profile</span>"));
    },
    expect: /nav-ia draws .*header-info draws/,
  },
  {
    name: "instrument: the product page naming its own palette again",
    script: "check-instrument.mjs",
    plant(dir) {
      const p = join(dir, "design/review/index.html");
      writeFileSync(p, readFileSync(p, "utf8").replace("background: var(--pp-bg, #141210); color: var(--pp-ink, #ece5da);", "background: #0f110c; color: #e4ead6;"));
    },
    expect: /superseded palette|declares background without/,
  },
  {
    name: "docs: the handoff's recorded count drifted from the record",
    script: "check-docs.mjs",
    plant(dir) {
      /* The wrong number is computed from the record, so the plant cannot go stale when a decision
       * is answered or withdrawn. */
      const answers = JSON.parse(readFileSync(join(dir, "design/review/answers.json"), "utf8"));
      const recorded = Object.values(answers).filter((v) => (Array.isArray(v) ? v.length : (v && v.sel || []).length) > 0).length;
      const p = join(dir, "design/HANDOFF.md");
      const total = catalogueDims(dir).length;
      writeFileSync(p, readFileSync(p, "utf8").replace(`— ${recorded} of ${total};`, `— ${recorded - 1} of ${total};`));
    },
    expect: /HANDOFF\.md states [0-9]+ of [0-9]+; the record holds/,
  },
  {
    name: "catalogue: a dimension with no statement of the shipped state",
    script: "check-catalogue.mjs",
    plant(dir) {
      const p = join(dir, "design/review/catalogue.js");
      writeFileSync(p, readFileSync(p, "utf8").replace('current: "The bar prints the site name as plain text', 'note: "The bar prints the site name as plain text'));
    },
    expect: /logo: no current-state line/,
  },
  {
    name: "catalogue: an option with no design-theory reason",
    script: "check-catalogue.mjs",
    plant(dir) {
      const p = join(dir, "design/review/catalogue.js");
      writeFileSync(p, readFileSync(p, "utf8").replace(', theory: "Indispensable: without it a row identifies nothing.', ', note: "Indispensable: without it a row identifies nothing.'));
    },
    expect: /task-card\/title: no design-theory reason/,
  },
  {
    name: "docs: the README stating a smaller option space than the catalogue",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "design/review/README.md");
      /* The count the README states moves with the catalogue, so the plant replaces whatever sentence
       * the copy holds rather than a number that was true once. */
      writeFileSync(p, readFileSync(p, "utf8").replace(/Twelve layers, \d+ dimensions, \d+ options\./, "Ten layers, 67 dimensions, 464 options."));
    },
    expect: /README\.md says ten layers, 67 dimensions, 464 options/i,
  },
  {
    name: "docs: an ownership row that swaps the owner's value with the demonstration",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "docs/decisions/0066-a-dimension-owns-the-role-that-is-its-subject.md");
      writeFileSync(p, readFileSync(p, "utf8").replace("| dark ground | `ground` = #141210 | `scheme` = #12140f |", "| dark ground | `ground` = #12140f | `scheme` = #141210 |"));
    },
    expect: /0066 says dark ground/,
  },
  {
    name: "docs: an ADR claiming a dimension the record does not hold",
    script: "check-docs.mjs",
    plant(dir) {
      /* The claimed dimension has to be one the record does not hold, and which ones those are moves
       * as the operator answers, so the plant reads the copy's own record instead of naming one. */
      const dims = catalogueDims(dir);
      const answers = JSON.parse(readFileSync(join(dir, "design/review/answers.json"), "utf8"));
      const open = dims.map((d, i) => ({ id: d.id, n: i + 1 })).find((d) => !answers[d.id]);
      const p = join(dir, "docs/decisions/0065-the-visual-direction-comes-from-the-record.md");
      writeFileSync(p, readFileSync(p, "utf8").replace("| ground (7) |", `| ${open.id} (${open.n}) |`));
    },
    expect: /0065 (restates|says) /,
  },
  {
    name: "docs: a decision row that states a question the record has not answered",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "design/HANDOFF.md");
      writeFileSync(p, readFileSync(p, "utf8").replace(/^\| 34 \| radius \|.*$/m, "| 34 | no-such-dimension | 2 px, the shipped corner |"));
    },
    expect: /names "no-such-dimension", which is not a dimension/,
  },
  {
    name: "docs: a resume step pointing at an already-answered dimension",
    script: "check-docs.mjs",
    plant(dir) {
      /* Same reason: the pointer moves, so the plant keeps the number and swaps in an answered id. */
      const dims = catalogueDims(dir);
      const answers = JSON.parse(readFileSync(join(dir, "design/review/answers.json"), "utf8"));
      const pointer = Number(readFileSync(join(dir, "design/review/current.txt"), "utf8").trim());
      const answered = dims.find((d) => answers[d.id]);
      const p = join(dir, "design/HANDOFF.md");
      writeFileSync(p, readFileSync(p, "utf8").replace(/currently \*\*\d+, [a-z][a-z-]+\*\*/, `currently **${pointer}, ${answered.id}**`));
    },
    expect: /already answered/,
  },
  {
    name: "docs: the handoff stating a smaller option space than the catalogue holds",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "design/HANDOFF.md");
      writeFileSync(p, readFileSync(p, "utf8").replace(/twelve layers, \d+ dimensions/i, "ten layers, 69 dimensions"));
    },
    expect: /HANDOFF\.md says ten layers, 69 dimensions/,
  },
  {
    name: "docs: the README recommending a server that cannot map the record",
    script: "check-docs.mjs",
    plant(dir) {
      const p = join(dir, "design/review/README.md");
      writeFileSync(p, readFileSync(p, "utf8").replace("bun design/review/serve.mjs --port 8766", "python3 -m http.server 8766"));
    },
    expect: /still recommends a plain static server|does not say to run/,
  },
  {
    name: "docs: a new instrument file the README does not list",
    script: "check-docs.mjs",
    plant(dir) {
      writeFileSync(join(dir, "design/review/unlisted-thing.mjs"), "// a file nobody documented\n");
    },
    expect: /does not list unlisted-thing\.mjs/,
  },
  {
    name: "litter: the generator writing to a file named '-'",
    script: "apply-tokens.mjs",
    plant(dir) {
      /* apply-tokens used to shell out with a temp path; passing "-" made the generator create a
       * file literally called "-" in the working tree. The guard turns that into a usage error. */
      const p = join(dir, "design/review/gen-tokens.mjs");
      writeFileSync(p, readFileSync(p, "utf8").replace(/if \(out === "-"\) \{[\s\S]*?process.exit\(2\);\n\}/, ""));
    },
    expect: /refusing to write|:root/,
  },
  {
    name: "coverage: a class no dimension owns",
    script: "check-coverage.mjs",
    plant(dir) {
      const p = join(dir, "design/pages/tasks.tsx");
      writeFileSync(p, readFileSync(p, "utf8").replace('className="', 'className="unowned-thing '));
    },
    expect: /no dimension owns it/,
  },
];

let caught = 0;
for (const c of CASES) {
  const dir = mkdtempSync(join(tmpdir(), "falsify-"));
  cpSync(root, dir, { recursive: true, filter: (src) => !src.includes(".git") && !src.includes("node_modules") });
  c.plant(dir);
  const result = run(dir, c.script);
  const output = `${result.stdout || ""}${result.stderr || ""}`;
  const wentRed = result.status !== 0;
  const forTheReason = c.expect.test(output);
  rmSync(dir, { recursive: true, force: true });
  if (wentRed && forTheReason) { caught += 1; console.log(`  caught   ${c.name}`); }
  else console.log(`  MISSED   ${c.name} — exit ${result.status}, ${wentRed ? "wrong reason" : "still green"}`);
}

console.log(`\n${caught}/${CASES.length} planted defects were caught for the right reason`);
process.exit(caught === CASES.length ? 0 : 1);
