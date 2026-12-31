import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

const READ_SCRIPT = "tools/bench/bench/bench-read.js";
const SUBMIT_SCRIPT = "tools/bench/bench/bench-submit.js";
const THRESHOLDS = "tools/bench/bench/thresholds.json";
const SPEC = { vus: 100, duration: "30m", readP95: 50, readP99: 120, submitP99: 250, errorRate: 0.001 } as const;

interface Thresholds {
  vus: number;
  duration: string;
  read: { p95_ms: number; p99_ms: number };
  submit_ack: { p99_ms: number };
  error_rate_exclusive: number;
}

function syntaxErrors(file: string, text: string): string[] {
  const body = text
    .replace(/^import .*?;\s*$/gm, "")
    .replace(/^export\s+default\s+function\b/gm, "function defaultEntry")
    .replace(/^export\s+/gm, "")
    .replace(/__ENV/g, "ENV");
  try {
    new Function(body);
    return [];
  } catch (error) {
    return [`${file} does not parse as JavaScript: ${error instanceof Error ? error.message : String(error)}`];
  }
}

function thresholdErrors(root: string): string[] {
  const path = join(root, THRESHOLDS);
  if (!existsSync(path)) return [`${THRESHOLDS} is missing`];
  let parsed: Thresholds;
  try {
    parsed = JSON.parse(readFileSync(path, "utf8")) as Thresholds;
  } catch (error) {
    return [`${THRESHOLDS} is not valid JSON: ${error instanceof Error ? error.message : String(error)}`];
  }
  const errors: string[] = [];
  if (parsed.vus !== SPEC.vus) errors.push(`${THRESHOLDS}: vus is ${parsed.vus}, backend-spec requires ${SPEC.vus}`);
  if (parsed.duration !== SPEC.duration) errors.push(`${THRESHOLDS}: duration is ${parsed.duration}, backend-spec requires ${SPEC.duration}`);
  if (parsed.read?.p95_ms !== SPEC.readP95) errors.push(`${THRESHOLDS}: read p95 is ${parsed.read?.p95_ms} ms, backend-spec requires ${SPEC.readP95} ms`);
  if (parsed.read?.p99_ms !== SPEC.readP99) errors.push(`${THRESHOLDS}: read p99 is ${parsed.read?.p99_ms} ms, backend-spec requires ${SPEC.readP99} ms`);
  if (parsed.submit_ack?.p99_ms !== SPEC.submitP99) errors.push(`${THRESHOLDS}: submit ACK p99 is ${parsed.submit_ack?.p99_ms} ms, backend-spec requires ${SPEC.submitP99} ms`);
  if (parsed.error_rate_exclusive !== SPEC.errorRate) errors.push(`${THRESHOLDS}: error rate is ${parsed.error_rate_exclusive}, backend-spec requires < ${SPEC.errorRate}`);
  return errors;
}

function scriptErrors(root: string): string[] {
  const errors: string[] = [];
  const cases: readonly { file: string; needles: readonly string[] }[] = [
    { file: READ_SCRIPT, needles: ["'p(95)<=50'", "'p(99)<=120'", "'rate<0.001'", "constant-vus", "BASE_URL", "TOKEN"] },
    { file: SUBMIT_SCRIPT, needles: ["'p(99)<=250'", "'rate<0.001'", "constant-vus", "BASE_URL", "TOKEN", "TASK_ID", "task_slug", "/api/v1/submissions"] },
  ];
  for (const entry of cases) {
    const path = join(root, entry.file);
    if (!existsSync(path)) {
      errors.push(`${entry.file} is missing`);
      continue;
    }
    const text = readFileSync(path, "utf8");
    errors.push(...syntaxErrors(entry.file, text));
    for (const needle of entry.needles) {
      if (!text.includes(needle)) errors.push(`${entry.file} lost the required threshold or setting ${needle}`);
    }
    if (!text.includes("__ENV.VUS || 100")) errors.push(`${entry.file} does not default VUS to 100`);
    if (!text.includes("__ENV.DURATION || '30m'")) errors.push(`${entry.file} does not default DURATION to 30m`);
  }
  const wrapperPath = join(root, "tools/bench/bench/run.sh");
  if (!existsSync(wrapperPath)) errors.push("tools/bench/bench/run.sh is missing");
  else {
    const wrapper = readFileSync(wrapperPath, "utf8");
    for (const needle of ["pins.json requires", "bench REFUSED: k6", "K6_BIN"]) {
      if (!wrapper.includes(needle)) errors.push(`run.sh lost ${needle}`);
    }
  }
  return errors;
}

function main(argv: readonly string[]): number {
  const index = argv.indexOf("--root");
  const root = index >= 0 && argv[index + 1] !== undefined ? argv[index + 1] : process.cwd();
  const errors = [...thresholdErrors(root), ...scriptErrors(root)];
  if (errors.length > 0) {
    console.error("bench FAILED");
    for (const error of errors) console.error(`  - ${error}`);
    return 1;
  }
  console.log(
    `  thresholds match backend-spec: 100 VUs for 30m, read p95 <= ${SPEC.readP95} ms / p99 <= ${SPEC.readP99} ms, ` +
      `submit ACK p99 <= ${SPEC.submitP99} ms, error rate < 0.1%; both k6 scripts parse and carry the fail thresholds`,
  );
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
