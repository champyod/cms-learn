#!/usr/bin/env bun
// The gate-needs gate: a falsifier whose check script reads build/safety must declare what the build provides.
//
// The requirement is derived from the gate's own command, not from a list: for every gate in
// tools/falsify/cases/*.ts whose check is a bash script, this reads that script and, when it names
// build/safety, requires the gate to carry `needs`. A gate that declares nothing would otherwise read a
// missing build as a caught defect — the wrong reason three tasks tonight were spent removing.
//
// Usage: bun run tools/check-gate-needs.ts [--root DIR]
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";

import type { Gate } from "./falsify/contract.ts";

const CASES = "tools/falsify/cases";
const BUILD_STATE = "build/safety";

interface Options {
  root: string;
}

function options(argv: readonly string[]): Options {
  let root = process.cwd();
  for (let index = 0; index < argv.length; index++) {
    if (argv[index] === "--root" && argv[index + 1] !== undefined) {
      root = argv[++index];
    }
  }
  return { root };
}

interface DeclaredGate {
  id: string;
  body: string;
  file: string;
}

/** One gate per `id:` occurrence; the body is what a `needs:` declaration would sit in. */
function gatesIn(file: string, text: string): DeclaredGate[] {
  const gates: DeclaredGate[] = [];
  let index = text.indexOf('id: "');
  while (index !== -1) {
    const next = text.indexOf('id: "', index + 1);
    const body = text.slice(index, next === -1 ? text.length : next);
    const id = /id: "([a-z0-9:_-]+)"/.exec(body)?.[1];
    if (id !== undefined) {
      gates.push({ id, body, file });
    }
    index = next;
  }
  return gates;
}

/** The bash script a gate's command runs, when it runs one. */
function commandScript(body: string): string | null {
  const command = /command:\s*\{\s*command:\s*"bash",\s*args:\s*\[\s*"([^"]+\.sh)"/s.exec(body);
  return command?.[1] ?? null;
}

function main(argv: readonly string[]): number {
  const { root } = options(argv);
  const directory = join(root, CASES);
  if (!existsSync(directory)) {
    console.error(`gate-needs FAILED: no case directory at ${directory}`);
    return 2;
  }
  const violations: string[] = [];
  let scanned = 0;
  let buildReaders = 0;
  for (const name of readdirSync(directory).filter((entry) => entry.endsWith(".ts"))) {
    const file = join(directory, name);
    for (const gate of gatesIn(file, readFileSync(file, "utf8"))) {
      scanned += 1;
      const script = commandScript(gate.body);
      if (script === null) {
        continue;
      }
      const scriptPath = join(root, script);
      if (!existsSync(scriptPath) || !readFileSync(scriptPath, "utf8").includes(BUILD_STATE)) {
        continue;
      }
      buildReaders += 1;
      if (!/needs:\s*\[/.test(gate.body)) {
        violations.push(
          `${gate.id} in ${CASES}/${name} declares no needs, but its check script ${script} reads ${BUILD_STATE} — add needs: [<the paths the build provides>] to the gate`,
        );
      }
    }
  }
  if (violations.length > 0) {
    console.error("gate-needs FAILED");
    for (const violation of violations) {
      console.error(`  ${violation}`);
    }
    return 1;
  }
  console.log(`  ${scanned} gate(s) scanned, ${buildReaders} read ${BUILD_STATE}; every one declares its needs`);
  return 0;
}

/// The gate's own falsification: the shipped cases pass, and a gate that reads the build without declaring it is named.
export const GATE_NEEDS_CHECK_GATE: Gate = {
  id: "gate-needs",
  stage: ["tools"],
  command: {
    command: "bun",
    args: ["run", "{repo}/tools/check-gate-needs.ts", "--root", "{root}"],
  },
  cases: [
    {
      name: "the shipped gates",
      expect: { status: "zero" },
    },
    {
      name: "a gate whose check reads the build and declares nothing",
      plant: [
        {
          kind: "write",
          path: "tools/check-orphan-build.sh",
          content:
            "#!/usr/bin/env bash\nset -uo pipefail\nrepo=\"$(cd \"$(dirname \"${BASH_SOURCE[0]}\")/..\" && pwd)\"\n[ -x \"$repo/build/safety/orphan-binary\" ] || exit 1\n",
        },
        {
          kind: "write",
          path: "tools/falsify/cases/orphan_probe.ts",
          content:
            'import type { Gate } from "../contract.ts";\n\nexport const ORPHAN_PROBE_GATE: Gate = {\n  id: "orphan-probe",\n  stage: [],\n  command: { command: "bash", args: ["tools/check-orphan-build.sh"] },\n  cases: [{ name: "control", expect: { status: "zero" } }],\n};\n',
        },
      ],
      expect: { status: "non-zero", message: "orphan-probe" },
    },
  ],
};

if (import.meta.main) {
  process.exitCode = main(process.argv.slice(2));
}
