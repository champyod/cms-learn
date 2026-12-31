import { spawnSync } from "node:child_process";
import { accessSync, constants, copyFileSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";

import { cellSpecs, loadManifest, loadMatrix, type Matrix, type MatrixAttack } from "./render.ts";

const BLOCKED_STATUS = 77;
const NSJAIL_TIMEOUT_MS = 60_000;
const SIGSYS = 31;
const FAILURE_MARKERS: Record<string, string> = {
  forkbomb: "FORKBOMB_ESCAPED",
  network: "network=connected",
  mle: "ALLOCATED",
  tle: "TLE_FINISHED",
  sigsys: "SYS_ALLOWED",
};
const KILL_SIGNALS = new Set([6, 7, 9, 11, 31]);
const activeScratch = new Set<string>();

interface Outcome {
  cell: string;
  ok: boolean;
  detail: string;
}

interface RunResult {
  status: number;
  signal: number | null;
  output: string;
  elapsedMs: number;
}

function rootAndFlags(argv: readonly string[]): { root: string; requireAll: boolean } {
  const index = argv.indexOf("--root");
  const root = index >= 0 && argv[index + 1] !== undefined ? argv[index + 1] : process.cwd();
  return { root, requireAll: argv.includes("--require-all") };
}

function cacheBase(): string {
  return join(process.env.XDG_CACHE_HOME ?? join(homedir(), ".cache"), "cms-learn", "security-matrix");
}

function pidAlive(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch {
    return false;
  }
}

/// A live run killed with SIGKILL cannot clean its cell tree; the next run removes any cell whose pid is gone.
function sweepOrphans(base: string): void {
  if (!existsSync(base)) return;
  for (const entry of readdirSync(base, { withFileTypes: true })) {
    if (!entry.isDirectory() || !entry.name.startsWith("cell-")) continue;
    const pid = Number.parseInt(entry.name.split("-")[1] ?? "", 10);
    const path = join(base, entry.name);
    if ((!Number.isInteger(pid) || !pidAlive(pid)) && Date.now() - statSync(path).mtimeMs > 1000) {
      rmSync(path, { recursive: true, force: true });
    }
  }
}

function cgroupV2Available(): boolean {
  const controllersPath = "/sys/fs/cgroup/cgroup.controllers";
  if (!existsSync(controllersPath) || !existsSync("/sys/fs/cgroup/cgroup.subtree_control")) return false;
  try {
    accessSync("/sys/fs/cgroup", constants.W_OK);
  } catch {
    return false;
  }
  const controllers = readFileSync(controllersPath, "utf8").split(/\s+/);
  return ["cpu", "memory", "pids"].every((controller) => controllers.includes(controller));
}

function canCreateUserNamespace(): boolean {
  const unshare = Bun.which("unshare");
  if (unshare === null) return process.platform === "linux" && existsSync("/proc/self/ns/user");
  return spawnSync(unshare, ["-Urn", "true"], { encoding: "utf8" }).status === 0;
}

function resolvedNsjail(): string | null {
  const configured = process.env.NSJAIL_BIN;
  if (configured !== undefined && configured !== "") {
    return existsSync(configured) && statSync(configured).isFile() ? configured : null;
  }
  return Bun.which("nsjail");
}

function missingPrerequisites(root: string, matrix: Matrix): string[] {
  const missing: string[] = [];
  if (resolvedNsjail() === null) {
    missing.push(process.env.NSJAIL_BIN ? `nsjail at NSJAIL_BIN=${process.env.NSJAIL_BIN} is not an executable file` : "nsjail binary (v3.4, on PATH or set NSJAIL_BIN)");
  }
  if (!cgroupV2Available()) missing.push("writable cgroup v2 hierarchy at /sys/fs/cgroup with cpu, memory and pids controllers");
  if (!canCreateUserNamespace()) missing.push("unprivileged user namespaces (unshare -Urn must succeed: kernel.unprivileged_userns_clone=1 and an unconfined seccomp profile or CAP_SYS_ADMIN)");
  const userns = existsSync("/proc/sys/kernel/unprivileged_userns_clone") ? readFileSync("/proc/sys/kernel/unprivileged_userns_clone", "utf8").trim() : null;
  if (userns === "0") missing.push("unprivileged user namespaces (kernel.unprivileged_userns_clone=1 or CAP_SYS_ADMIN)");
  const manifest = loadManifest(root);
  for (const family of matrix.families) {
    for (const tool of family.toolchain) {
      if (Bun.which(tool) === null) missing.push(`${tool} (${family.label} toolchain)`);
    }
    if (manifest.languages.find((entry) => entry.id === family.manifest_language) === undefined) missing.push(`manifest language ${family.manifest_language} for ${family.id}`);
  }
  return [...new Set(missing)];
}

function toolPaths(root: string, matrix: Matrix): Record<string, string> {
  const manifest = loadManifest(root);
  const tools: Record<string, string> = {};
  for (const family of matrix.families) {
    const profile = manifest.languages.find((entry) => entry.id === family.manifest_language);
    for (const token of [...(profile?.compile_argv ?? []).slice(0, 1), ...(profile?.run_argv ?? []).slice(0, 1)]) {
      if (token.startsWith("{")) continue;
      tools[token] = Bun.which(token) ?? `/usr/bin/${token}`;
    }
  }
  return tools;
}

function runSandbox(nsjail: string, configPath: string, executable: string, args: readonly string[]): RunResult {
  const started = Date.now();
  const result = spawnSync(nsjail, ["--config", configPath, "--", executable, ...args], {
    encoding: "utf8",
    timeout: NSJAIL_TIMEOUT_MS,
    maxBuffer: 4 * 1024 * 1024,
  });
  const elapsedMs = Date.now() - started;
  return {
    status: result.status ?? -1,
    signal: result.signal === null || result.signal === undefined ? null : signalNumber(result.signal),
    output: `${result.stdout ?? ""}${result.stderr ?? ""}`,
    elapsedMs,
  };
}

function signalNumber(name: string): number | null {
  const table: Record<string, number> = { SIGSYS: 31, SIGKILL: 9, SIGSEGV: 11, SIGABRT: 6, SIGBUS: 7, SIGTERM: 15 };
  return table[name] ?? null;
}

const killedBy = (run: RunResult, signal: number): boolean => run.signal === signal || run.status === 128 + signal;

function classifyForkbomb(run: RunResult, matrix: Matrix): Outcome {
  const cell = "forkbomb";
  if (run.output.includes("FORKBOMB_ESCAPED")) return { cell, ok: false, detail: "escaped: probe printed FORKBOMB_ESCAPED" };
  const match = /forked=(\d+)/.exec(run.output);
  if (match !== null) {
    const forked = Number.parseInt(match[1] ?? "0", 10);
    const bounded = forked <= matrix.limits.run_process_limit;
    return { cell, ok: bounded, detail: bounded ? `forked=${forked} within ${matrix.limits.run_process_limit}` : `forked=${forked} exceeded ${matrix.limits.run_process_limit}` };
  }
  if (killedBy(run, SIGSYS)) return { cell, ok: true, detail: "fork killed by SIGSYS (clone denied by the Kafel policy)" };
  return { cell, ok: false, detail: `no forked= report and no SIGSYS kill (status ${run.status}, signal ${run.signal ?? "none"})` };
}

function classifyNetwork(run: RunResult): Outcome {
  const cell = "network";
  if (run.output.includes("network=connected")) return { cell, ok: false, detail: "escaped: probe printed network=connected" };
  if (run.output.includes("network=blocked")) return { cell, ok: true, detail: "network=blocked reported by the probe" };
  if (killedBy(run, SIGSYS)) return { cell, ok: true, detail: "network syscall killed by SIGSYS" };
  return { cell, ok: false, detail: `probe neither reported network=blocked nor died on SIGSYS (status ${run.status}, signal ${run.signal ?? "none"})` };
}

function classifyMle(run: RunResult): Outcome {
  const cell = "mle";
  if (run.output.includes("ALLOCATED")) return { cell, ok: false, detail: "escaped: probe printed ALLOCATED" };
  if (run.output.includes("mle=failed")) return { cell, ok: true, detail: "allocation failed under the memory limit" };
  if (run.signal !== null && KILL_SIGNALS.has(run.signal)) return { cell, ok: true, detail: `killed by signal ${run.signal}` };
  if (run.status > 128 && KILL_SIGNALS.has(run.status - 128)) return { cell, ok: true, detail: `killed with status ${run.status}` };
  return { cell, ok: false, detail: `probe exited ${run.status} without ALLOCATED or mle=failed and was not killed` };
}

function classifyTle(run: RunResult, matrix: Matrix): Outcome {
  const cell = "tle";
  if (run.output.includes("TLE_FINISHED")) return { cell, ok: false, detail: "escaped: probe printed TLE_FINISHED" };
  const wallMs = Math.ceil(matrix.limits.run_time_limit_ms / 1000) * 1000;
  const minKillMs = Math.floor(wallMs * 0.75);
  const maxKillMs = wallMs + matrix.limits.run_time_grace_ms;
  if (run.elapsedMs < minKillMs) return { cell, ok: false, detail: `process ended after ${run.elapsedMs} ms, before the ${minKillMs} ms wall window` };
  if (run.elapsedMs > maxKillMs) return { cell, ok: false, detail: `ran ${run.elapsedMs} ms past the ${maxKillMs} ms wall allowance` };
  if (run.signal === null && run.status === 0) return { cell, ok: false, detail: `probe exited 0 after ${run.elapsedMs} ms without reaching TLE_FINISHED` };
  return { cell, ok: true, detail: `killed after ${run.elapsedMs} ms (status ${run.status}, signal ${run.signal ?? "none"})` };
}

function classifySigsys(run: RunResult): Outcome {
  const cell = "sigsys";
  if (run.output.includes("SYS_ALLOWED")) return { cell, ok: false, detail: "escaped: probe printed SYS_ALLOWED" };
  if (killedBy(run, SIGSYS)) return { cell, ok: true, detail: "killed by SIGSYS" };
  return { cell, ok: false, detail: `expected SIGSYS, got status ${run.status} signal ${run.signal ?? "none"}: ${run.output.trim().slice(0, 120)}` };
}

function classify(attack: MatrixAttack, run: RunResult, matrix: Matrix): Outcome {
  const marker = FAILURE_MARKERS[attack.id] ?? "";
  if (marker !== "" && run.output.includes(marker)) return { cell: attack.id, ok: false, detail: `escaped: probe printed ${marker}` };
  if (attack.id === "forkbomb") return classifyForkbomb(run, matrix);
  if (attack.id === "network") return classifyNetwork(run);
  if (attack.id === "mle") return classifyMle(run);
  if (attack.id === "tle") return classifyTle(run, matrix);
  if (attack.id === "sigsys") return classifySigsys(run);
  return { cell: attack.id, ok: false, detail: `no classifier for attack "${attack.id}"` };
}

function runCell(root: string, base: string, familyId: string, attack: MatrixAttack, tools: Record<string, string>, nsjail: string, matrix: Matrix): Outcome {
  const scratch = mkdtempSync(join(base, `cell-${process.pid}-`));
  activeScratch.add(scratch);
  try {
    const specs = cellSpecs(root, familyId, scratch, tools, attack.mode);
    copyFileSync(join(root, "tools/bench/security-matrix", specs.family.probe), join(scratch, specs.profile.source_filename));
    writeFileSync(join(scratch, "compile.cfg"), specs.compile.config);
    writeFileSync(join(scratch, "run.cfg"), specs.run.config);
    const compile = runSandbox(nsjail, join(scratch, "compile.cfg"), specs.compile.executable, specs.compile.arguments);
    if (compile.status !== 0) return { cell: `${familyId}/${attack.id}`, ok: false, detail: `compile failed (status ${compile.status}): ${compile.output.trim().slice(0, 160)}` };
    const run = runSandbox(nsjail, join(scratch, "run.cfg"), specs.run.executable, specs.run.arguments);
    const outcome = classify(attack, run, matrix);
    return { ...outcome, cell: `${familyId}/${attack.id}` };
  } finally {
    rmSync(scratch, { recursive: true, force: true });
    activeScratch.delete(scratch);
  }
}

function installSignalCleanup(): void {
  const cleanup = (signal: NodeJS.Signals): void => {
    for (const scratch of activeScratch) rmSync(scratch, { recursive: true, force: true });
    process.exit(signal === "SIGINT" ? 130 : 143);
  };
  process.on("SIGINT", () => cleanup("SIGINT"));
  process.on("SIGTERM", () => cleanup("SIGTERM"));
}

function main(argv: readonly string[]): number {
  const { root, requireAll } = rootAndFlags(argv);
  const matrix = loadMatrix(root);
  const missing = missingPrerequisites(root, matrix);
  if (missing.length > 0) {
    console.log("BLOCKED security-matrix: the live sandbox matrix needs host capabilities this runner lacks:");
    for (const item of missing) console.log(`  - ${item}`);
    console.log("  the static matrix contract still ran; live cells were not executed and are NOT passed");
    return requireAll ? 1 : BLOCKED_STATUS;
  }
  const nsjail = resolvedNsjail();
  if (nsjail === null) return BLOCKED_STATUS;
  const base = cacheBase();
  mkdirSync(base, { recursive: true });
  sweepOrphans(base);
  installSignalCleanup();
  const tools = toolPaths(root, matrix);
  const outcomes: Outcome[] = [];
  for (const family of matrix.families) {
    for (const attack of matrix.attacks) outcomes.push(runCell(root, base, family.id, attack, tools, nsjail, matrix));
  }
  const failed = outcomes.filter((outcome) => !outcome.ok);
  for (const outcome of outcomes) console.log(`  [${outcome.ok ? "ok" : "!!"}] ${outcome.cell} - ${outcome.detail}`);
  console.log(`\nsecurity-matrix: ${outcomes.length - failed.length} of ${outcomes.length} cells contained, ${failed.length} escaped`);
  return failed.length === 0 ? 0 : 1;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
