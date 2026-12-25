// C++ gate: the one command that decides whether the C++ half of this repo is safe to ship.
//
// What it owns vs what it delegates — the split matters, and it is the reason this is TypeScript at all:
//   CMake presets own the flags     → the binary the gate tests is the binary the build produces
//   ctest owns pass/fail per case   → "it printed the right thing" is a test, not a shell comparison
//   clang-tidy owns static analysis → classes of defect ASan/UBSan cannot see (they only see what runs)
//   this file owns reporting        → typed findings, one line of output, a reason when it fails
//
// It never decides whether C++ is correct; it reads what the toolchain said and refuses to soften it.

import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync } from "node:fs";
import { availableParallelism, tmpdir } from "node:os";
import { dirname, isAbsolute, join, relative } from "node:path";

import {
  hasFailure,
  parseCompilerOutput,
  parseTidyOutput,
  rulesOf,
  type Finding,
} from "./diagnostics.ts";

export interface GateReport {
  ok: boolean;
  /** Reference executables the build produced. */
  targets: number;
  /** ctest cases that ran and passed. */
  cases: number;
  /** ctest cases that did not run, by name — a skip is never counted as a pass. */
  skipped: string[];
  /** Translation units clang-tidy analysed. */
  analysed: number;
  /** Whether static analysis ran at all; the fast tier turns it off and says so in its verdict. */
  tidy: boolean;
  /** Workers the static analysis was split across; 0 when it did not run. */
  workers: number;
  /** Wall time the static analysis took, in milliseconds; 0 when it did not run. */
  analysisMillis: number;
  findings: Finding[];
  /** Human-readable reasons, in the order they were discovered. Empty when ok. */
  reasons: string[];
}

interface RunResult {
  status: number;
  output: string;
}

function run(command: string, args: string[], cwd: string, env?: Record<string, string>): RunResult {
  const result = spawnSync(command, args, {
    cwd,
    encoding: "utf8",
    env: { ...process.env, ...env },
    maxBuffer: 32 * 1024 * 1024,
  });
  return {
    status: result.status ?? 127,
    // cmake writes build output to stderr; both streams belong to the same report.
    output: `${result.stdout ?? ""}${result.stderr ?? ""}`,
  };
}

/**
 * The install directory of the compiler that builds the tree, which clang-tidy has to be pointed at.
 *
 * clang++ resolves the libstdc++ it was configured for, not the one the build compiled against, so a
 * unit that includes <expected> dies on a header the compiler itself read fine. g++ names its own
 * include directory, and one dirname step up is the install directory --gcc-install-dir wants. The
 * answer is derived on every run and never written down: the repository carries the command, not the
 * host's path — and a derivation that fails is a reason, never a tidy run with incomplete flags.
 */
function standardLibraryDir(root: string): { dir: string } | { reason: string } {
  const command = "g++ -print-file-name=include";
  const derived = run("g++", ["-print-file-name=include"], root);
  if (derived.status !== 0) {
    return { reason: `standard-library directory unknown: ${command} exited ${derived.status}` };
  }
  const include = derived.output.trim();
  // A driver that cannot find the file prints its own argument back, which is a relative name; taking it
  // would hand clang-tidy a directory that is not the compiler's install tree.
  if (!isAbsolute(include) || !existsSync(include)) {
    return {
      reason: `standard-library directory unknown: ${command} named no existing absolute include directory`,
    };
  }
  const dir = dirname(include);
  if (!existsSync(dir)) {
    return { reason: `standard-library directory unknown: the install directory named by ${command} does not exist` };
  }
  return { dir };
}

/** More than one clang-tidy over a slice of the units; four is what the memory a unit costs allows. */
const DEFAULT_TIDY_WORKERS = 4;

/** What the shell needs to treat a value as one word, whatever it contains. */
function shellQuote(value: string): string {
  return `'${value.replaceAll("'", "'\\''")}'`;
}

/** The pool size: what CMS_TIDY_WORKERS names, else a small fixed default, never more than the units. */
function tidyWorkerCount(units: number): number {
  const requested = Number(process.env.CMS_TIDY_WORKERS ?? "");
  const workers = Number.isInteger(requested) && requested > 0 ? requested : Math.min(DEFAULT_TIDY_WORKERS, availableParallelism());
  return Math.max(1, Math.min(workers, units));
}

/**
 * Splits the units round-robin: sorted paths cluster by directory, and a contiguous slice would hand one
 * worker the heavy half of the tree while another idles. Every unit lands in exactly one slice.
 */
function tidySlices(units: string[], workers: number): string[][] {
  const slices: string[][] = Array.from({ length: workers }, () => []);
  units.forEach((unit, index) => slices[index % workers].push(unit));
  return slices.filter((slice) => slice.length > 0);
}

interface TidyPoolResult {
  /** Every finding the workers reported, in slice order; the set a single run would have printed. */
  findings: Finding[];
  /** One line per worker that did not finish cleanly; empty when every unit was read. */
  failures: string[];
  /** The slices, in worker order. */
  slices: string[][];
  /** Wall time of the pool, in milliseconds. */
  millis: number;
}

/**
 * Runs clang-tidy as a pool: each worker gets one slice of the units and writes its own report.
 *
 * The pool exists because one clang-tidy over every unit is the whole cost of the slow pass. Slices are
 * disjoint, so the merged finding set is the single run's set with nothing lost or counted twice; and a
 * worker that dies leaves its units unread, which must fail the gate rather than pass as an empty slice.
 * Every worker is handed the same compiler install directory, so no slice is analysed against another
 * standard library.
 */
export function analyseTidy(root: string, units: string[], workers: number, gccInstallDir: string): TidyPoolResult {
  const slices = tidySlices(units, workers);
  const scratch = mkdtempSync(join(tmpdir(), "cms-tidy-"));
  const database = join(root, "build", TIDY_PRESET);
  const config = join(root, ".clang-tidy");
  const started = Date.now();
  // The compile database is written by the compiler that builds the tree, so it can carry an option
  // only that compiler knows; clang refuses an unknown -W option and would fail a unit it understands.
  // The install directory is what makes clang read the same standard library the build did; it reaches
  // every worker through this list and is never printed, because a gate log travels with the repository.
  const flags = [
    "-p",
    database,
    "--config-file",
    config,
    "-extra-arg=-Wno-unknown-warning-option",
    `--extra-arg=--gcc-install-dir=${gccInstallDir}`,
  ];
  // Each worker is a subshell of its own: without the parentheses the `&` would background only the
  // status write and the workers would run one after another.
  const commands = slices.map(
    (slice, index) =>
      `( ${["clang-tidy", ...flags, ...slice].map(shellQuote).join(" ")} > ${shellQuote(join(scratch, `worker-${index}.out`))} 2>&1; printf '%s' $? > ${shellQuote(join(scratch, `worker-${index}.status`))} )`,
  );
  const launched = spawnSync("bash", ["-c", `${commands.join(" & ")} & wait`], {
    cwd: root,
    encoding: "utf8",
    maxBuffer: 32 * 1024 * 1024,
  });
  const millis = Date.now() - started;

  const outputs = slices.map((_, index) => {
    const output = join(scratch, `worker-${index}.out`);
    const status = join(scratch, `worker-${index}.status`);
    return {
      output: existsSync(output) ? readFileSync(output, "utf8") : "",
      status: existsSync(status) ? Number(readFileSync(status, "utf8").trim()) : null,
    };
  });
  const parsed = outputs.map((worker) => parseTidyOutput(worker.output));
  const failures: string[] = [];
  if (launched.status !== 0) {
    failures.push(`clang-tidy pool failed (exit ${launched.status ?? "signal"})`);
  }
  for (const [index, worker] of outputs.entries()) {
    const slice = slices[index];
    const name = `clang-tidy worker ${index + 1}/${slices.length}`;
    if (worker.status === null || Number.isNaN(worker.status)) {
      failures.push(`${name} did not report a status on ${slice.length} unit(s): ${slice[0]}`);
      continue;
    }
    if (worker.status !== 0 || hasFailure(parsed[index])) {
      const rules = rulesOf(parsed[index]);
      const lastLine = worker.output.split("\n").map((line) => line.trim()).filter(Boolean).at(-1) ?? "";
      failures.push(
        `${name} (exit ${worker.status}) on ${slice.length} unit(s): ${rules.join(", ") || lastLine.slice(0, 140) || slice[0]}`,
      );
    }
  }
  const findings = parsed.flatMap((worker) => worker.findings);
  rmSync(scratch, { recursive: true, force: true });
  return { findings, failures, slices, millis };
}

/** Every `.cpp` this repo ships, found on disk rather than trusted from a manifest. */
export function cppSources(root: string): string[] {
  const found: string[] = [];
  const walk = (dir: string): void => {
    if (!existsSync(dir)) return;
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      const path = join(dir, entry.name);
      if (entry.isDirectory()) {
        if (entry.name === "build" || entry.name === "node_modules") continue;
        walk(path);
      } else if (entry.name.endsWith(".cpp")) {
        found.push(path);
      }
    }
  };
  walk(join(root, "content/tasks"));
  walk(join(root, "core"));
  walk(join(root, "references"));
  walk(join(root, "api"));
  walk(join(root, "judge"));
  return found.sort();
}

interface TestOutcome {
  /** Cases ctest registered in this build tree. */
  total: number;
  /** Cases that did not run, with the status ctest gave them. */
  notRun: { name: string; status: string }[];
}

const NOT_RUN_STATUSES = new Set(["Skipped", "Disabled", "Not Run"]);

/// The one case that proves both object readers against a real store. It must never be an accepted skip.
const STORE_PROOF = "api_object_readers_e2e";

// ctest names the cases it did not run in a trailing section and marks each of them in the per-case
// listing; both are read because a disabled case appears only in the listing.
const NOT_RUN_LINE = /^\s*\d+ - (.+?) \((\w[\w ]*)\)[ \t]*$/gm;
const NOT_RUN_CASE_LINE = /^\s*\d+\/\d+ Test\s+#\d+:\s+(.+?)[ \t.]+\*\*\*([\w][\w ]*)/gm;

function readTestOutcome(output: string): TestOutcome {
  const total = Number(/out of (\d+)/.exec(output)?.[1] ?? 0);
  const notRun = new Map<string, string>();

  const summaryAt = output.indexOf("The following tests did not run:");
  if (summaryAt >= 0) {
    for (const match of output.slice(summaryAt).matchAll(NOT_RUN_LINE)) {
      notRun.set(match[1], match[2]);
    }
  }
  for (const match of output.matchAll(NOT_RUN_CASE_LINE)) {
    if (NOT_RUN_STATUSES.has(match[2])) notRun.set(match[1], match[2]);
  }

  return { total, notRun: [...notRun].map(([name, status]) => ({ name, status })) };
}

/** The test binaries a configured test directory has to leave behind. */
const TEST_SUITES = [
  { suite: "core/tests", binary: "cms_core_tests" },
  { suite: "db/tests", binary: "cms_db_tests" },
  { suite: "db/tests", binary: "cms_db_connection_tests" },
];

function missingSuites(build: string): string {
  const absent = TEST_SUITES.filter((entry) => !existsSync(join(build, entry.suite, entry.binary))).map(
    (entry) => `${entry.suite} (${entry.binary})`,
  );
  return absent.length > 0 ? `no test binary under ${absent.join(", ")}` : "the test suites registered no case";
}

/** The live database is the only dependency a case is allowed to be missing. */
function isLiveDatabaseConfigured(): boolean {
  return (process.env.CMSLEAN_TEST_DSN ?? "") !== "";
}

/** Components db/CMakeLists.txt adds only when the vcpkg tree supplies sqlpp23 and Drogon. */
const DATABASE_COMPONENTS = ["cms::db", "cms::db_drogon"];

// clang-tidy needs a clang++ compile database, which the sanitizer preset does not produce, so static
// analysis always builds its own tree regardless of the preset the caller gated.
const TIDY_PRESET = "tidy";

/** The proto target proto/CMakeLists.txt adds when the tidy tree resolved gRPC/protobuf support. */
const PROTO_TARGET = "cms_proto";

/**
 * Where cms_proto writes its generated cms/v1 headers, relative to the build directory.
 */
const PROTO_GENERATED_DIR = join("proto", "generated", "cms", "v1");

const PROTO_HEADER_INCLUDE = /^\s*#\s*include\s*[<"]cms\/v1\/[^>"]+[>"]/m;

/** Whether the tidy configure wired proto/cms_proto, whose generated sources enter the compile database. */
function tidyConfiguredProto(tidyBuild: string): boolean {
  const database = join(tidyBuild, "compile_commands.json");
  return existsSync(database) && readFileSync(database, "utf8").includes(join(tidyBuild, "proto", "generated"));
}

/** Units that include a generated cms/v1 header, which a tidy tree without cms_proto cannot resolve. */
function protoHeaderUnitCount(units: readonly string[]): number {
  let count = 0;
  for (const unit of units) {
    if (existsSync(unit) && PROTO_HEADER_INCLUDE.test(readFileSync(unit, "utf8"))) count += 1;
  }
  return count;
}

/**
 * Generates the proto headers into the tidy tree before clang-tidy reads the compile database.
 *
 * The tidy configure records `-isystem build/tidy/proto/generated` in the compile commands but does not run
 * the protoc custom command, so the cms/v1 headers the gRPC units include do not exist until cms_proto is
 * built; without them every proto-using unit reports "file not found" instead of its real diagnostics.
 */
export function ensureTidyProtoHeaders(tidyBuild: string, units: readonly string[], cwd: string): string | null {
  if (!tidyConfiguredProto(tidyBuild)) {
    const needing = protoHeaderUnitCount(units);
    if (needing === 0) return null;
    return `${needing} translation unit(s) include cms/v1 headers but the tidy tree has no ${PROTO_TARGET} target; install the gRPC/protobuf toolchain so the tidy configure adds it`;
  }
  const built = run("cmake", ["--build", tidyBuild, "--target", PROTO_TARGET, "--parallel"], cwd);
  if (built.status !== 0) {
    const diagnostics = parseCompilerOutput(built.output);
    return `tidy proto generation (${PROTO_TARGET}) failed: ${rulesOf(diagnostics).join(", ") || unexplainedReason(built.output)}`;
  }
  const generated = join(tidyBuild, PROTO_GENERATED_DIR);
  if (!existsSync(generated) || !readdirSync(generated).some((name) => name.endsWith(".pb.h"))) {
    return `tidy proto generation (${PROTO_TARGET}) left no cms/v1/*.pb.h under build/${TIDY_PRESET}/proto/generated`;
  }
  return null;
}

interface ComponentAudit {
  /** Components the configure never added, although the vcpkg tree is present. */
  missing: string[];
  /** False when the configure left no trace to read, so the components cannot be confirmed. */
  traced: boolean;
}

/** The same tree tools/check-scaffold.sh treats as "dependencies installed". */
function hasInstalledDependencies(root: string): boolean {
  return ["build/vcpkg_installed", "vcpkg_installed"].some((prefix) => {
    const dir = join(root, prefix);
    if (!existsSync(dir)) return false;
    return readdirSync(dir, { withFileTypes: true }).some(
      (entry) => entry.isDirectory() && existsSync(join(dir, entry.name, "include")),
    );
  });
}

function auditDatabaseComponents(root: string, traceFile: string): ComponentAudit {
  if (!hasInstalledDependencies(root)) return { missing: [], traced: true };
  if (!existsSync(traceFile)) return { missing: [], traced: false };
  const trace = readFileSync(traceFile, "utf8");
  return {
    missing: DATABASE_COMPONENTS.filter((name) => !trace.includes(`add_library(${name} `)),
    traced: true,
  };
}

/** The output's own explanation when no diagnostic rule matched — kept to one summary line, never "see output". */
function unexplainedReason(output: string): string {
  const lines = output.split("\n");
  const errorAt = lines.findIndex((line) => line.startsWith("CMake Error"));
  if (errorAt !== -1) {
    const header = lines[errorAt];
    const messageLines: string[] = [];
    for (let index = errorAt + 1; index < lines.length; index++) {
      const line = lines[index];
      if (/^Call Stack/.test(line) || line.trim() === "") {
        break;
      }
      messageLines.push(line.trim());
    }
    const message = messageLines.join(" ");
    const location = /CMake Error at ([^:\n]+):([0-9]+)/.exec(header);
    const frame = lines.slice(errorAt).find((line) => /^\s+[^:\n]+:[0-9]+ \(/.test(line))?.trim();
    const where = location !== null ? `${location[1]}:${location[2]}` : "cmake";
    const variable = /(\w+) is not set/.exec(message)?.[1];
    const target = variable === undefined ? null : new RegExp(`Point ${variable} at ([^.\\n]+)`).exec(message);
    const suffix = ` (${where}${frame !== undefined ? `; first frame ${frame}` : ""})`;
    if (variable !== undefined) {
      return `${variable} is not set${target !== null ? `; point ${variable} at ${target[1].trim()}` : ""}${suffix}`;
    }
    return `${message}${suffix}`;
  }
  const notable = lines.map((line) => line.trim()).filter((line) => line !== "" && !line.startsWith("-- "));
  return notable.slice(0, 3).join("; ") || output.trim().split("\n")[0] || "cmake said nothing";
}

export function runGate(root: string, options: { tidy?: boolean } = {}): GateReport {
  const tidy = options.tidy ?? true;
  const report: GateReport = {
    ok: false,
    targets: 0,
    cases: 0,
    skipped: [],
    analysed: 0,
    tidy,
    workers: 0,
    analysisMillis: 0,
    findings: [],
    reasons: [],
  };

  if (cppSources(root).length === 0) {
    report.reasons.push("no C++ source found — an empty run is not a pass");
    return report;
  }

  const cpp = root;
  // Which tree the gate builds is the caller's decision, not this file's: the same verdict has to come
  // out of a fast lane that leaves the api out and a full lane that includes it, and every step below —
  // configure, build, ctest, the trace — must read the one preset or it reports on a tree it never built.
  const preset = process.env.CMS_CPP_PRESET ?? "safety";
  const build = join(root, "build", preset);
  mkdirSync(build, { recursive: true });
  const traceFile = join(build, "configure-trace.txt");

  // 1. Configure. Presets, not ad-hoc flags: this is where the sanitizer and warning set come from.
  //    The trace is how a component that a found dependency should have added is confirmed, so a
  //    dependency the tree has but the configure dropped cannot hide behind a green build.
  const configured = run("cmake", ["--preset", preset, `--trace-redirect=${traceFile}`], cpp);
  if (configured.status !== 0) {
    report.findings.push(...parseCompilerOutput(configured.output).findings);
    report.reasons.push(`configure failed: ${rulesOf(parseCompilerOutput(configured.output)).join(", ") || unexplainedReason(configured.output)}`);
    return report;
  }

  const components = auditDatabaseComponents(root, traceFile);
  if (!components.traced) {
    report.reasons.push("the configure wrote no trace, so the database components cannot be confirmed");
    return report;
  }
  if (components.missing.length > 0) {
    report.reasons.push(
      `database component(s) missing from the configure although the vcpkg tree is present: ${components.missing.join(", ")}`,
    );
    return report;
  }

  // 2. Build under ASan + UBSan + -Werror.
  const built = run("cmake", ["--build", "--preset", preset], cpp);
  const buildDiagnostics = parseCompilerOutput(built.output);
  report.findings.push(...buildDiagnostics.findings);
  if (built.status !== 0 || hasFailure(buildDiagnostics)) {
    report.reasons.push(`build failed: ${rulesOf(buildDiagnostics).join(", ") || unexplainedReason(built.output)}`);
    return report;
  }
  report.targets = (built.output.match(/Built target /g) ?? []).length;

  // 3. Run the cases. The examples are the specification; ctest is what turns them into a verdict.
  // CMS_CTEST_EXCLUDE exists for the falsification harness, whose staged tree cannot carry the shipped data,
  // so the cases that assert that data fail there for a reason no planted defect caused. No preset and no CI
  // job sets it, so a gate run excludes nothing unless its caller asked it to.
  const exclude = process.env.CMS_CTEST_EXCLUDE ?? "";
  const tested = run(
    "ctest",
    exclude === "" ? ["--preset", preset, "--output-on-failure"] : ["--preset", preset, "-E", exclude, "--output-on-failure"],
    cpp,
  );
  const outcome = readTestOutcome(tested.output);
  report.cases = Math.max(outcome.total - outcome.notRun.length, 0);
  report.skipped = outcome.notRun.map((entry) => entry.name);

  // Catch2 is looked up at configure time, so its absence leaves a green build with no case at all.
  if (outcome.total === 0) {
    report.reasons.push(`no ctest case ran — ${missingSuites(build)}; an empty run is not a pass`);
    return report;
  }

  if (tested.status !== 0) {
    // Only (Failed) lines are failures. Matching every numbered line also counted the (Skipped) ones, so
    // a tree with skips reported them as red. The name runs to the status, not to its first word —
    // `(\S+)` turned three failing names beginning with "a" into the reason "a, a, a".
    const failed = [...tested.output.matchAll(/^\s*\d+\s+-\s+(.+?)\s+\((?:Failed|Timeout|Exception)\)\s*$/gm)].map(
      (match) => match[1].trim(),
    );
    const detail = failed.length > 0 ? failed.slice(0, 3).join(", ") : "see output";
    report.reasons.push(`ctest failed${failed.length > 3 ? ` (+${failed.length - 3} more)` : ""}: ${detail}`);
    // A sanitizer report on stdout/stderr of the test is not in the ctest summary — surface it, with its
    // detail: "runtime error:" alone names nothing, while "signed integer overflow" names the defect. CMake
    // re-indents a failed test's stderr and wraps long lines, so the report is rejoined before it is read:
    // a message split after "signed" must not become the reason "runtime error: signed".
    const flat = tested.output.replace(/\n\s+/g, " ");
    const crash = /(ERROR: (?:Address|Leak)Sanitizer[^\n]*|runtime error: [^\n]*|stack-buffer-overflow[^\n]*)/.exec(
      flat,
    );
    if (crash) report.reasons.push(`sanitizer: ${crash[0].split(/\s+#\d/)[0].trim().slice(0, 200)}`);

    // A summary names the case; the case's own output names the reason. ctest prints it with
    // --output-on-failure, and a gate that keeps it to itself is a gate that makes every failure a
    // hypothesis.
    const marker = tested.output.indexOf("***Failed");
    const tail = marker === -1 ? tested.output : tested.output.slice(marker);
    const caseOutput = tail.split("The following tests FAILED")[0].trim().split("\n").slice(0, 140).join("\n");
    if (caseOutput !== "") report.reasons.push(`failing case output:\n${caseOutput}`);
    return report;
  }

  // The store proof rests on the objects image, not on the live database, so no missing dependency explains its
  // absence: a suite that drops it has dropped the only case both object readers run in.
  const storeProofMissing = outcome.notRun.filter((entry) => entry.name.includes(STORE_PROOF));
  if (storeProofMissing.length > 0) {
    const names = storeProofMissing.map((entry) => `${entry.name} (${entry.status})`).join(", ");
    report.reasons.push(
      `the store proof did not run: ${names} — the case that proves both object readers must run, and a missing database does not explain it`,
    );
    return report;
  }

  // The live database is the one dependency a case may be missing; anything else that stops a case
  // from running — a disabled case, a guard that fired with the database configured — is a failure.
  const liveDatabase = isLiveDatabaseConfigured();
  const unexplained = outcome.notRun.filter((entry) => entry.status !== "Skipped" || liveDatabase);
  if (unexplained.length > 0) {
    const names = unexplained.map((entry) => `${entry.name} (${entry.status})`).join(", ");
    report.reasons.push(
      liveDatabase
        ? `case(s) skipped although CMSLEAN_TEST_DSN is set: ${names}`
        : `case(s) disabled rather than run: ${names}`,
    );
    return report;
  }

  if (!tidy) {
    report.ok = true;
    return report;
  }

  // 4. Static analysis over the compile database the build just produced.
  // The directory clang-tidy must be given belongs to the compiler that builds the tree, so it is
  // derived here rather than written down; a run that cannot derive it stops instead of analysing
  // every unit against a standard library the build never used.
  const standardLibrary = standardLibraryDir(cpp);
  if ("reason" in standardLibrary) {
    report.reasons.push(standardLibrary.reason);
    return report;
  }
  const tidyConfigured = run("cmake", ["--preset", TIDY_PRESET], cpp);
  const tidyBuild = join(root, "build", TIDY_PRESET);
  const database = join(tidyBuild, "compile_commands.json");
  if (tidyConfigured.status !== 0 || !existsSync(database)) {
    report.reasons.push("tidy configure produced no compile_commands.json");
    return report;
  }

  const units = new Set<string>();
  for (const entry of JSON.parse(readFileSync(database, "utf8")) as { file: string }[]) {
    if (entry.file.startsWith(root) && entry.file.endsWith(".cpp") && !entry.file.includes("/build/")) {
      units.add(entry.file);
    }
  }
  if (units.size === 0) {
    report.reasons.push("clang-tidy had no translation unit to analyse");
    return report;
  }

  const unitList = [...units].sort();
  const protoRefusal = ensureTidyProtoHeaders(tidyBuild, unitList, cpp);
  if (protoRefusal !== null) {
    report.reasons.push(protoRefusal);
    return report;
  }

  // --config-file is explicit: the config lives at the repository root, while the sources live under content/tasks/,
  // and clang-tidy only walks up from the file — without this flag the curated check set silently
  // never applies and the gate reports a clean sweep it never performed.
  // No --warnings-as-errors on the command line: clang-tidy 23 takes it as an *optional argument*, so a
  // bare flag swallows the first source path and reports "no input files specified" — which then parses
  // as if it were a diagnostic. Promotion belongs in .clang-tidy (`WarningsAsErrors: '*'`), where it
  // is visible and applies the same way to a human running the tool by hand.
  const pool = analyseTidy(cpp, unitList, tidyWorkerCount(unitList.length), standardLibrary.dir);
  report.findings.push(...pool.findings);
  report.analysed = unitList.length;
  report.workers = pool.slices.length;
  report.analysisMillis = pool.millis;
  if (pool.failures.length > 0) {
    // Name the rule first, then the workers that did not finish: a dead worker left units unread, so
    // the slice count alone must never read as a clean sweep.
    const rules = rulesOf({ findings: pool.findings, unlocated: [] });
    if (rules.length > 0) report.reasons.push(`clang-tidy: ${rules.join(", ")}`);
    report.reasons.push(...pool.failures.slice(0, 3));
    return report;
  }

  report.ok = true;
  return report;
}

/** The version line of a tool, or "<tool> missing" — a gate that cannot say what it ran is unprovable. */
function toolVersion(root: string, command: string[]): string {
  const result = run(command[0], command.slice(1), root);
  // gcc answers "g++ (GCC) 16.1.1 …", clang "Ubuntu clang version 18.1.3", clang-tidy puts "LLVM
  // version 23.1.1" on its second line — so take the first line that actually carries a version number.
  const numbered = result.output
    .split("\n")
    .map((line) => line.trim())
    .filter((line) => /\d+\.\d+/.test(line));
  return (numbered[0] ?? `${command[0]} missing`).slice(0, 80);
}

/**
 * The analysis part of the summary.
 *
 * A count of zero from a run that stopped before the analysis is true and reads false: "0 unit(s) analysed … 0 finding(s)"
 * says the analysis found nothing when it never ran. A verdict that did not happen is named, with the reason the gate
 * stopped, so the summary can only be read for what it is.
 */
function analysisLine(report: GateReport): string {
  if (!report.tidy) return "static analysis skipped (fast tier)";
  if (report.analysed === 0) {
    const stopped = report.reasons[0] ?? "the gate stopped before it";
    return `static analysis did not run — no unit was analysed, so the finding count says nothing (${stopped})`;
  }
  return `${report.analysed} unit(s) analysed in ${report.workers} worker(s) in ${Math.round(report.analysisMillis / 1000)} s`;
}

export function format(report: GateReport, root: string): string {
  const parts = [
    `${report.targets} target(s) built`,
    `${report.cases} case(s) passed`,
    analysisLine(report),
    report.ok ? "0 finding(s)" : `${report.findings.length} finding(s)`,
  ];
  // Which tools produced the verdict is part of the verdict: clang-tidy's check set grows between major
  // versions, so "green on 23" and "green on 18" are different claims. Printing the versions makes that
  // difference visible in the log instead of mysterious.
  const versions = `${toolVersion(root, ["g++", "--version"])} / ${toolVersion(root, ["clang++", "--version"])} / ${toolVersion(root, ["clang-tidy", "--version"])}`;
  // A skipped case is printed by name on every run: a partial run that looks exactly like a full one is
  // how a live suite stops being exercised without anyone noticing.
  const skip =
    report.skipped.length === 0
      ? []
      : [
          `           skipped: ${report.skipped.join(", ")}${isLiveDatabaseConfigured() ? "" : " (CMSLEAN_TEST_DSN is not set)"}`,
        ];
  const head = `cpp gate — ${parts.join(" · ")}\n${[...skip, `           ${versions}`].join("\n")}`;
  if (report.ok) return head;

  const lines = [head];
  for (const reason of report.reasons) lines.push(`  FAIL ${reason}`);
  for (const finding of report.findings.filter((f) => f.level !== "note").slice(0, 5)) {
    lines.push(`       ${relative(root, finding.file)}:${finding.line}:${finding.column} ${finding.rule || finding.message}`);
  }
  return lines.join("\n");
}

if (import.meta.main) {
  const args = process.argv.slice(2);
  // Only an explicit --no-tidy turns static analysis off; anything else keeps the full gate.
  const root = args.find((argument) => !argument.startsWith("--")) ?? join(import.meta.dir, "../..");
  const report = runGate(root, { tidy: !args.includes("--no-tidy") });
  console.log(format(report, root));
  process.exit(report.ok ? 0 : 1);
}
