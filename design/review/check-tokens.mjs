/* Round-trips the record through the generator: what gen-tokens emits must be exactly
 * what answers.json says, so a hand-edited tokens.css cannot drift from the record.
 * Run: node design/review/check-tokens.mjs */
import { readFileSync, mkdtempSync, rmSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpdir } from "node:os";

const here = dirname(fileURLToPath(import.meta.url));
const answers = JSON.parse(readFileSync(join(here, "answers.json"), "utf8"));
const source = readFileSync(join(here, "catalogue.js"), "utf8");
const window = {};
new Function("window", source)(window);
const dims = window.DESIGN_CATALOGUE.layers.flatMap((l) => l.dimensions);
const pick = (id) => { const a = answers[id]; return Array.isArray(a) ? a[0] || "" : (a && a.sel && a.sel[0]) || ""; };
const option = (id) => { const d = dims.find((x) => x.id === id); const c = pick(id); return d && c ? d.options.find((o) => o.id === c) : undefined; };

const dir = mkdtempSync(join(tmpdir(), "tokens-"));
const out = join(dir, "candidate.css");
const gen = spawnSync(process.execPath, [join(here, "gen-tokens.mjs"), "--allow-invalid", out], { encoding: "utf8" });
if (!readFileSync(out, "utf8").includes(":root")) { console.error("generator produced no :root block"); process.exit(1); }
const css = readFileSync(out, "utf8");


/* A generated file has to be the same file every run and a file a parser can read: the rebuild is a
 * build step, and a build step whose output wobbles is not build-ready. */
const second = join(dir, "second.css");
const rerun = spawnSync(process.execPath, [join(here, "gen-tokens.mjs"), "--allow-invalid", second], { encoding: "utf8" });
const again = readFileSync(second, "utf8");
if (again !== css) { console.error("the generator is not deterministic: two runs differ"); process.exit(1); }
const decls = [...css.matchAll(/--([a-z0-9-]+):\s*([^;]+);/g)].map((m) => m[1]);
if (new Set(decls).size !== decls.length) { console.error("the generator emits a duplicate name"); process.exit(1); }
if ((css.match(/\{/g) || []).length !== (css.match(/\}/g) || []).length) { console.error("the generated block has unbalanced braces"); process.exit(1); }

rmSync(dir, { recursive: true, force: true });
const value = (name) => { const m = css.match(new RegExp(`--${name}:\\s*([^;]+);`)); return m ? m[1].trim() : null; };
const expected = [];
const ground = option("ground");
const accent = option("accent");
const light = option("light-set");
const base = Number(pick("base-size"));
const ratio = { "1.125": 1.125, "1.2": 1.2, "1.25": 1.25, "1.333": 1.333, "1.414": 1.414, "1.5": 1.5, "1.618": 1.618 }[pick("scale")];
if (ground) {
  /* The muted tone may be moved by its own decision, so the expectation follows the same rule the
   * generator follows: the muted-tone answer wins over the ground's demonstration value. */
  const mutedTone = option("muted-tone");
  const muted = (mutedTone && mutedTone.demo && mutedTone.demo.muted) || ground.demo.muted;
  expected.push(["bg", ground.demo.bg], ["text", ground.demo.ink], ["muted", muted]);
}
if (accent) expected.push(["accent", accent.demo.bg], ["accent-ink", accent.demo.on]);
if (light) { expected.push(["light-bg", light.demo.light.bg], ["light-accent", light.demo.light.acc]); }
if (base && ratio) expected.push(["font-size", `${base}px`], ["font-size-sm", `${+(base / ratio).toFixed(1)}px`]);
/* One name for the code role: `--font-mono`, which is what web/app.css consumes. The value is the
 * shipped face until `code-family` (73) is answered. */
if (option("code-face") && !option("code-family")) expected.push(["font-mono", `"Arundina Sans Mono", ui-monospace, SFMono-Regular, "JetBrains Mono", Menlo, monospace`]);
if (option("density")) expected.push(["density-list", "8px"], ["density-statement", "16px"]);

const failures = expected.filter(([name, want]) => value(name) !== want).map(([name, want]) => `${name}: generator ${value(name)} vs record ${want}`);
const missing = ["bg", "text", "accent", "font-size"].filter((n) => value(n) === null).map((n) => `${n}: missing from the candidate`);
for (const [name, want] of expected) console.log(`  ${failures.some((f) => f.startsWith(name + ":")) ? "FAIL" : "ok  "} ${name} = ${want}`);
console.log(failures.length + missing.length === 0 ? `round-trip clean over ${expected.length} values` : [...failures, ...missing].join("\n"));
process.exit(failures.length + missing.length === 0 ? 0 : 1);
