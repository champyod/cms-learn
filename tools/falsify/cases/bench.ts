import type { FalsifyCase, Gate } from "../contract.ts";

const red = (message: string): FalsifyCase["expect"] => ({ status: "non-zero", message, messageMatch: "case-insensitive" });

/// The k6 benchmark harness: thresholds.json and both k6 scripts must carry the backend-spec numbers
/// (100 VUs for 30m, read p95 <= 50 ms / p99 <= 120 ms, submit ACK p99 <= 250 ms, error rate < 0.1%)
/// and parse as JavaScript. Each case weakens one number or breaks one script.
export const BENCH_GATE: Gate = {
  id: "bench",
  stage: ["tools"],
  command: { command: "bash", args: ["tools/bench/bench/run.sh", "--static-only"] },
  cases: [
    {
      name: "control",
      expect: { status: "zero" },
    },
    {
      name: "read-p95-threshold-weakened-in-script",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-read.js", find: "'p(95)<=50'", replace: "'p(95)<=500'" }],
      expect: red("bench-read.js lost the required threshold or setting 'p(95)<=50'"),
    },
    {
      name: "read-p99-threshold-weakened-in-script",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-read.js", find: "'p(99)<=120'", replace: "'p(99)<=900'" }],
      expect: red("bench-read.js lost the required threshold or setting 'p(99)<=120'"),
    },
    {
      name: "submit-ack-threshold-weakened-in-script",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-submit.js", find: "'p(99)<=250'", replace: "'p(99)<=900'" }],
      expect: red("bench-submit.js lost the required threshold or setting 'p(99)<=250'"),
    },
    {
      name: "error-rate-threshold-loosened",
      plant: [{ kind: "replaceAll", path: "tools/bench/bench/bench-submit.js", find: "'rate<0.001'", replace: "'rate<0.01'", matches: 2 }],
      expect: red("bench-submit.js lost the required threshold or setting 'rate<0.001'"),
    },
    {
      name: "thresholds-file-read-p95-changed",
      plant: [
        {
          kind: "json",
          path: "tools/bench/bench/thresholds.json",
          edits: [{ kind: "set", pointer: ["read", "p95_ms"], value: 500 }],
        },
      ],
      expect: red("read p95 is 500 ms, backend-spec requires 50 ms"),
    },
    {
      name: "thresholds-file-error-rate-changed",
      plant: [
        {
          kind: "json",
          path: "tools/bench/bench/thresholds.json",
          edits: [{ kind: "set", pointer: ["error_rate_exclusive"], value: 0.01 }],
        },
      ],
      expect: red("error rate is 0.01, backend-spec requires < 0.001"),
    },
    {
      name: "duration-default-shortened",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-read.js", find: "__ENV.DURATION || '30m'", replace: "__ENV.DURATION || '10m'" }],
      expect: red("bench-read.js does not default DURATION to 30m"),
    },
    {
      name: "vus-default-lowered",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-submit.js", find: "__ENV.VUS || 100", replace: "__ENV.VUS || 10" }],
      expect: red("bench-submit.js does not default VUS to 100"),
    },
    {
      name: "script-does-not-parse",
      plant: [{ kind: "patch", path: "tools/bench/bench/bench-submit.js", find: "export const options = {", replace: "export const options = {{" }],
      expect: red("does not parse as JavaScript"),
    },
    {
      name: "k6-version-mismatch-refused",
      plant: [
        {
          kind: "run",
          script: "printf '#!/bin/sh\\necho k6-v1.0.0-wrong\\n' > stub-k6 && chmod +x stub-k6",
          verify: "test -x stub-k6 && ./stub-k6 version | grep -q 'k6-v1.0.0-wrong'",
        },
      ],
      command: {
        command: "bash",
        args: ["tools/bench/bench/run.sh"],
        env: { K6_BIN: "{root}/stub-k6", BASE_URL: "http://127.0.0.1:1", TOKEN: "probe", TASK_ID: "probe" },
      },
      expect: red("pins.json requires 2.4.0"),
    },
    {
      name: "executor-replaced",
      plant: [{ kind: "replaceAll", path: "tools/bench/bench/bench-read.js", find: "executor: 'constant-vus'", replace: "executor: 'per-vu-iterations'", matches: 1 }],
      expect: red("bench-read.js lost the required threshold or setting constant-vus"),
    },
  ],
};
