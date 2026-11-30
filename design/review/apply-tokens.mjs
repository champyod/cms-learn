/* Writes web/tokens.css from the record, and refuses when the record cannot yet fill it.
 *
 * Run: node design/review/apply-tokens.mjs [--check]
 *
 * The refusal is the point: a token file missing a name web/app.css consumes does not fail loudly,
 * it renders as nothing, so the app loses a colour and nobody is told. This checks the names before
 * it writes anything, and --check reports without touching the file.
 */
import { readFileSync, writeFileSync, mkdtempSync, rmSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, "..", "..");
const checkOnly = process.argv.includes("--check");

const scratch = mkdtempSync(join(tmpdir(), "tokens-"));
const out = join(scratch, "candidate.css");
const derived = spawnSync(process.execPath, [join(here, "gen-tokens.mjs"), "--allow-invalid", out], { encoding: "utf8" });
let css = "";
try { css = readFileSync(out, "utf8"); } catch { /* the generator refused */ }
rmSync(scratch, { recursive: true, force: true });
const rootBlock = css.indexOf(":root");
if (derived.status !== 0 || rootBlock === -1) {
  console.error("the generator produced no :root block; not writing anything");
  process.exit(1);
}
css = css.slice(rootBlock);

const app = readFileSync(join(root, "web/app.css"), "utf8");
const consumed = [...app.matchAll(/var\(--([a-z0-9-]+)\)/g)].map((m) => m[1]);
const defined = new Set([...css.matchAll(/--([a-z0-9-]+):/g)].map((m) => m[1]));
const missing = [...new Set(consumed)].filter((n) => !defined.has(n));

if (missing.length) {
  console.error(`refusing to write web/tokens.css: ${missing.length} name(s) web/app.css consumes would be undefined`);
  for (const n of missing) console.error(`  - --${n}`);
  console.error("answer the dimensions that own them, or record the deferral with a reason, then run again.");
  process.exit(1);
}

const header = `/* cms-learn design tokens — generated from design/review/answers.json.
 * Do not edit by hand: change the record and run node design/review/apply-tokens.mjs.
 * The direction and its reasons live in docs/decisions/0065-*.md. */
`;
const body = header + css.trimEnd() + "\n";
if (checkOnly) {
  console.log(`ok — ${defined.size} names defined, every one web/app.css consumes is present (--check, nothing written)`);
  process.exit(0);
}
writeFileSync(join(root, "web/tokens.css"), body);
console.log(`wrote web/tokens.css — ${defined.size} names, all ${new Set(consumed).size} consumed names covered`);
