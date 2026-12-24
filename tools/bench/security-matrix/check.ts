import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";

import { cellSpecs, loadManifest, loadMatrix, type Matrix, type MatrixAttack, type MatrixFamily } from "./render.ts";

const REQUIRED_FAMILIES = ["c17", "cpp20", "python3_cpython", "java_lts", "rust"];
const REQUIRED_ATTACKS = ["forkbomb", "network", "mle", "tle", "sigsys"];
const NETWORK_SYSCALLS = [
  "socket", "socketpair", "bind", "listen", "accept", "accept4", "connect", "sendto", "recvfrom",
  "sendmsg", "recvmsg", "sendmmsg", "recvmmsg", "shutdown", "getsockname", "getpeername", "socketcall",
];
const ESCAPE_SYSCALLS = [
  "mount", "umount2", "pivot_root", "chroot", "unshare", "setns", "ptrace", "process_vm_readv",
  "process_vm_writev", "bpf", "perf_event_open", "kexec_load", "init_module", "finit_module",
  "delete_module", "reboot", "swapon", "swapoff", "acct", "settimeofday", "clock_settime",
  "sethostname", "setdomainname", "keyctl", "add_key", "request_key", "io_uring_setup",
];
const TREE_SITTER = new RegExp("\\b(" + [...NETWORK_SYSCALLS, ...ESCAPE_SYSCALLS].join("|") + ")\\b");

interface ParsedPolicy {
  file: string;
  name: string;
  use: string;
  allowed: string[];
}

function policyFiles(root: string): string[] {
  const dir = join(root, "deploy/nsjail/kafel");
  if (!existsSync(dir)) return [];
  return readdirSync(dir).filter((entry) => entry.endsWith(".kafel")).sort();
}

function parsePolicy(file: string, text: string): { policy: ParsedPolicy | null; errors: string[] } {
  const errors: string[] = [];
  const header = /^POLICY\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{\s*ALLOW\s*\{([^}]*)\}\s*\}\s*USE\s+([A-Za-z_][A-Za-z0-9_]*)\s+DEFAULT\s*$/.exec(text.trim());
  if (header === null) return { policy: null, errors: [`deploy/nsjail/kafel/${file} is not a default-deny POLICY <name> { ALLOW { ... } } USE <name> DEFAULT file`] };
  const name = header[1] ?? "";
  const use = header[3] ?? "";
  if (name !== use) errors.push(`deploy/nsjail/kafel/${file} declares POLICY ${name} but ends with USE ${use} DEFAULT`);
  const allowed = (header[2] ?? "").split(/[,\s]+/).filter((token) => token !== "");
  if (allowed.length === 0) errors.push(`deploy/nsjail/kafel/${file} allows no syscall at all; every program needs at least read/write/exit`);
  return { policy: { file, name, use, allowed }, errors };
}

function policyErrors(root: string, attacks: readonly MatrixAttack[]): string[] {
  const errors: string[] = [];
  const files = policyFiles(root);
  if (files.length === 0) errors.push("deploy/nsjail/kafel holds no .kafel policy");
  const sigsys = attacks.find((attack) => attack.id === "sigsys")?.forbidden_syscalls ?? [];
  for (const file of files) {
    const text = readFileSync(join(root, "deploy/nsjail/kafel", file), "utf8");
    const parsed = parsePolicy(file, text);
    errors.push(...parsed.errors);
    if (parsed.policy === null) continue;
    const forbidden = new Set([...NETWORK_SYSCALLS, ...ESCAPE_SYSCALLS, ...sigsys]);
    for (const allowed of parsed.policy.allowed) {
      if (forbidden.has(allowed)) errors.push(`deploy/nsjail/kafel/${file} allows forbidden syscall ${allowed}`);
      if (TREE_SITTER.test(allowed)) errors.push(`deploy/nsjail/kafel/${file} allows escape or network syscall ${allowed}`);
    }
  }
  return errors;
}

function familyErrors(root: string, matrix: Matrix): string[] {
  const errors: string[] = [];
  const ids = matrix.families.map((family) => family.id);
  for (const required of REQUIRED_FAMILIES) if (!ids.includes(required)) errors.push(`matrix.json has no family "${required}"`);
  for (const extra of ids) if (!REQUIRED_FAMILIES.includes(extra)) errors.push(`matrix.json names unknown family "${extra}"`);
  for (const family of matrix.families) errors.push(...oneFamilyErrors(root, matrix, family));
  return errors;
}

function oneFamilyErrors(root: string, matrix: Matrix, family: MatrixFamily): string[] {
  const errors: string[] = [];
  const manifest = loadManifest(root);
  const profile = manifest.languages.find((entry) => entry.id === family.manifest_language);
  if (profile === undefined) {
    return [`family "${family.id}" names manifest language "${family.manifest_language}", which deploy/nsjail/languages.json does not define`];
  }
  const probePath = join(root, "tools/bench/security-matrix", family.probe);
  if (!existsSync(probePath)) errors.push(`family "${family.id}" probe ${family.probe} is missing`);
  else {
    const probe = readFileSync(probePath, "utf8");
    for (const attack of matrix.attacks) {
      if (!probe.includes(`"${attack.mode}"`) && !probe.includes(`'${attack.mode}'`)) errors.push(`probe ${family.probe} does not handle mode "${attack.mode}"`);
    }
  }
  for (const kafel of [profile.kafel_compile, profile.kafel_run]) {
    if (!existsSync(join(root, "deploy/nsjail/kafel", kafel))) errors.push(`family "${family.id}" names kafel policy ${kafel}, which deploy/nsjail/kafel does not contain`);
  }
  if (family.toolchain.length === 0) errors.push(`family "${family.id}" names no toolchain command`);
  return errors;
}

function attackErrors(matrix: Matrix): string[] {
  const errors: string[] = [];
  const ids = matrix.attacks.map((attack) => attack.id);
  for (const required of REQUIRED_ATTACKS) if (!ids.includes(required)) errors.push(`matrix.json has no attack "${required}"`);
  for (const extra of ids) if (!REQUIRED_ATTACKS.includes(extra)) errors.push(`matrix.json names unknown attack "${extra}"`);
  const limits = matrix.limits;
  if (!limits.clone_newnet) errors.push("matrix limits must keep clone_newnet true");
  if (limits.run_process_limit <= 0 || limits.run_process_limit > limits.rlimit_nproc) errors.push("matrix run_process_limit must be positive and no larger than rlimit_nproc");
  if (limits.memory_limit_mb <= 0 || limits.compile_memory_limit_mb <= 0) errors.push("matrix memory limits must be positive");
  if (limits.run_time_limit_ms <= 0 || limits.run_time_grace_ms <= 0 || limits.compile_time_limit_ms <= 0) errors.push("matrix time limits must be positive");
  for (const attack of matrix.attacks) {
    if (attack.mode === "" || attack.expect === "") errors.push(`attack "${attack.id}" needs a mode and an expected outcome`);
    if (attack.description.trim() === "") errors.push(`attack "${attack.id}" needs a description`);
  }
  return errors;
}

function renderErrors(root: string): string[] {
  const errors: string[] = [];
  const matrix = loadMatrix(root);
  const manifest = loadManifest(root);
  const tools: Record<string, string> = {};
  for (const family of matrix.families) {
    const profile = manifest.languages.find((entry) => entry.id === family.manifest_language);
    for (const tool of [...(profile?.compile_argv ?? []).slice(0, 1), ...(profile?.run_argv ?? []).slice(0, 1)]) {
      if (!tool.startsWith("{")) tools[tool] = `/usr/bin/${tool}`;
    }
  }
  for (const family of matrix.families) {
    let specs: ReturnType<typeof cellSpecs>;
    try {
      specs = cellSpecs(root, family.id, "/sandbox-scratch", tools, "forkbomb");
    } catch (error) {
      errors.push(`family "${family.id}" cannot render a sandbox config: ${error instanceof Error ? error.message : String(error)}`);
      continue;
    }
    for (const [phase, sandbox] of [["compile", specs.compile], ["run", specs.run]] as const) {
      const config = sandbox.config;
      if (!config.includes("clone_newnet: true")) errors.push(`${family.id} ${phase} config does not set clone_newnet: true`);
      if (!config.includes(`mount { src: "/" dst: "/" is_bind: true rw: false }`)) errors.push(`${family.id} ${phase} config does not make the rootfs read-only`);
      if (!config.includes("use_cgroupv2: true")) errors.push(`${family.id} ${phase} config does not enable cgroup v2`);
      if (!config.includes("seccomp_string: ")) errors.push(`${family.id} ${phase} config carries no seccomp_string`);
      const writable = config.split("\n").filter((line) => line.includes("mount {") && line.includes("rw: true"));
      if (writable.length !== 1 || !writable[0]?.includes("dst: \"/work\"")) errors.push(`${family.id} ${phase} config makes a path other than /work writable`);
      if (phase === "run" && !config.includes(`cgroup_pids_max: ${matrix.limits.run_process_limit}`)) errors.push(`${family.id} run config does not cap processes at ${matrix.limits.run_process_limit}`);
      if (phase === "run" && !config.includes(`time_limit: ${Math.ceil(matrix.limits.run_time_limit_ms / 1000)}`)) errors.push(`${family.id} run config does not set the wall limit`);
    }
  }
  return errors;
}

function main(argv: readonly string[]): number {
  const rootIndex = argv.indexOf("--root");
  const root = rootIndex >= 0 && argv[rootIndex + 1] !== undefined ? argv[rootIndex + 1] : process.cwd();
  const errors: string[] = [];
  let matrix: Matrix;
  try {
    matrix = loadMatrix(root);
  } catch (error) {
    console.error(`security-matrix FAILED: cannot read matrix.json: ${error instanceof Error ? error.message : String(error)}`);
    return 1;
  }
  errors.push(...attackErrors(matrix), ...familyErrors(root, matrix), ...policyErrors(root, matrix.attacks), ...renderErrors(root));
  if (errors.length > 0) {
    console.error("security-matrix FAILED");
    for (const error of errors) console.error(`  - ${error}`);
    return 1;
  }
  console.log(
    `  ${matrix.families.length} language families x ${matrix.attacks.length} attacks = ${matrix.families.length * matrix.attacks.length} cells; ` +
      `${policyFiles(root).length} Kafel policies are default-deny and omit network, escape, ptrace and symlink syscalls; rendered configs keep clone_newnet and a read-only rootfs`,
  );
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
