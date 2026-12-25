import { existsSync, readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";

import { cellSpecs, loadManifest, loadMatrix, type Matrix, type MatrixAttack, type MatrixFamily } from "./render.ts";

const REQUIRED_FAMILIES = ["c17", "cpp20", "python3_cpython", "java_lts", "rust"];
const REQUIRED_ATTACKS = ["forkbomb", "network", "mle", "tle", "sigsys"];
const BYTES_PER_MIB = 1024 * 1024;
const KAFEL_TABLE_FILE = "kafel-amd64-syscalls.txt";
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
// AF_UNIX IPC primitives a runtime needs. They never open egress: socket, connect and the send family
// stay denied, and every sandbox sets clone_newnet. No other policy may allow them.
const IPC_SYSCALL_ALLOWLIST: Readonly<Record<string, readonly string[]>> = {
  "java.run.kafel": ["socketpair"],
  "rust.compile.kafel": ["socketpair", "recvfrom"],
};
const DENY_ACTIONS = new Set(["ERRNO", "KILL", "KILL_PROCESS", "KILL_THREAD", "DENY"]);
const TREE_SITTER = new RegExp("\\b(" + [...NETWORK_SYSCALLS, ...ESCAPE_SYSCALLS].join("|") + ")\\b");

interface Token {
  kind: "word" | "number" | "punct";
  text: string;
}

interface Cursor {
  tokens: readonly Token[];
  index: number;
}

interface PolicyAction {
  name: string;
  syscalls: string[];
}

interface ParsedPolicy {
  file: string;
  name: string;
  allowed: string[];
  denied: string[];
  defined: string[];
  defaultAction: string;
}

function policyFiles(root: string): string[] {
  const dir = join(root, "deploy/nsjail/kafel");
  if (!existsSync(dir)) return [];
  return readdirSync(dir).filter((entry) => entry.endsWith(".kafel")).sort();
}

function kafelSyscalls(root: string): Set<string> | null {
  const path = join(root, "tools/bench/security-matrix", KAFEL_TABLE_FILE);
  if (!existsSync(path)) return null;
  const names = readFileSync(path, "utf8")
    .split("\n")
    .map((line) => line.trim())
    .filter((line) => line !== "" && !line.startsWith("#"));
  return new Set(names);
}

function tokenizePolicy(text: string): { tokens: Token[]; defined: string[] } | { error: string } {
  const defined: string[] = [];
  const lines: string[] = [];
  for (const raw of text.split("\n")) {
    const line = raw.replace(/\/\/.*$/, "").trim();
    if (line === "") continue;
    const define = /^#define\s+([A-Za-z_][A-Za-z0-9_]*)\s+[0-9]+$/.exec(line);
    if (define !== null) {
      defined.push(define[1] ?? "");
      continue;
    }
    if (line.startsWith("#") || line.startsWith("/*")) return { error: `unsupported directive: ${line}` };
    lines.push(line);
  }
  const tokens: Token[] = [];
  const source = lines.join(" ");
  let index = 0;
  while (index < source.length) {
    const rest = source.slice(index);
    const space = /^\s+/.exec(rest);
    if (space !== null) {
      index += space[0].length;
      continue;
    }
    const word = /^[A-Za-z_][A-Za-z0-9_]*/.exec(rest);
    if (word !== null) {
      tokens.push({ kind: "word", text: word[0] });
      index += word[0].length;
      continue;
    }
    const number = /^[0-9]+/.exec(rest);
    if (number !== null) {
      tokens.push({ kind: "number", text: number[0] });
      index += number[0].length;
      continue;
    }
    const punct = /^[{}()]|^,/.exec(rest);
    if (punct !== null) {
      tokens.push({ kind: "punct", text: punct[0] });
      index += punct[0].length;
      continue;
    }
    return { error: `unexpected character "${rest[0] ?? ""}"` };
  }
  return { tokens, defined };
}

function takeWord(cursor: Cursor): string | null {
  const token = cursor.tokens[cursor.index];
  if (token?.kind !== "word") return null;
  cursor.index++;
  return token.text;
}

function takePunct(cursor: Cursor, text: string): boolean {
  const token = cursor.tokens[cursor.index];
  if (token?.kind !== "punct" || token.text !== text) return false;
  cursor.index++;
  return true;
}

function parseAction(cursor: Cursor): string | null {
  const name = takeWord(cursor);
  if (name === null) return null;
  if (name !== "ERRNO") return name;
  if (!takePunct(cursor, "(")) return null;
  const parameter = cursor.tokens[cursor.index];
  if (parameter?.kind !== "number") return null;
  cursor.index++;
  return takePunct(cursor, ")") ? name : null;
}

function parsePolicyEntries(cursor: Cursor): { actions: PolicyAction[] } | { error: string } {
  const actions: PolicyAction[] = [];
  while (!takePunct(cursor, "}")) {
    if (actions.length > 0 && !takePunct(cursor, ",")) return { error: "action blocks are separated by commas" };
    const action = parseAction(cursor);
    if (action === null) return { error: "expected an action block" };
    if (!takePunct(cursor, "{")) return { error: `action ${action} needs a syscall list` };
    const syscalls: string[] = [];
    while (!takePunct(cursor, "}")) {
      if (takePunct(cursor, ",")) continue;
      const word = takeWord(cursor);
      if (word === null) return { error: `action ${action} has a malformed syscall list` };
      syscalls.push(word);
    }
    if (syscalls.length === 0) return { error: `action ${action} has an empty syscall list` };
    actions.push({ name: action, syscalls });
  }
  return { actions };
}

function parsePolicyText(file: string, text: string): { policy: ParsedPolicy | null; errors: string[] } {
  const fail = (reason: string): { policy: null; errors: string[] } => ({
    policy: null,
    errors: [`deploy/nsjail/kafel/${file} is not a default-deny POLICY: ${reason}`],
  });
  const lexed = tokenizePolicy(text);
  if ("error" in lexed) return fail(lexed.error);
  const cursor: Cursor = { tokens: lexed.tokens, index: 0 };
  if (takeWord(cursor) !== "POLICY") return fail("expected POLICY");
  const name = takeWord(cursor);
  if (name === null) return fail("policy name is missing");
  if (!takePunct(cursor, "{")) return fail("policy block is missing");
  const entries = parsePolicyEntries(cursor);
  if ("error" in entries) return fail(entries.error);
  const allowBlocks = entries.actions.filter((action) => action.name === "ALLOW");
  if (allowBlocks.length !== 1) return fail("exactly one ALLOW block is required");
  const unknown = entries.actions.find((action) => action.name !== "ALLOW" && !DENY_ACTIONS.has(action.name));
  if (unknown !== undefined) return fail(`action ${unknown.name} is neither ALLOW nor a deny action`);
  if (takeWord(cursor) !== "USE") return fail("expected USE <policy>");
  if (takeWord(cursor) !== name) return fail("USE must reference the declared policy");
  if (takeWord(cursor) !== "DEFAULT") return fail("expected DEFAULT <deny action>");
  const defaultAction = parseAction(cursor);
  if (defaultAction === null) return fail("DEFAULT needs a deny action such as KILL or KILL_PROCESS");
  if (!DENY_ACTIONS.has(defaultAction)) return fail(`DEFAULT ${defaultAction} is not a deny action`);
  if (cursor.index !== cursor.tokens.length) return fail("trailing tokens after the DEFAULT action");
  const allowed = allowBlocks.flatMap((block) => block.syscalls);
  const denied = entries.actions.filter((action) => action.name !== "ALLOW").flatMap((block) => block.syscalls);
  return { policy: { file, name, allowed, denied, defined: lexed.defined, defaultAction }, errors: [] };
}

function policyErrors(root: string, attacks: readonly MatrixAttack[]): string[] {
  const errors: string[] = [];
  const files = policyFiles(root);
  if (files.length === 0) errors.push("deploy/nsjail/kafel holds no .kafel policy");
  const known = kafelSyscalls(root);
  if (known === null) errors.push(`tools/bench/security-matrix/${KAFEL_TABLE_FILE} is missing`);
  const sigsys = attacks.find((attack) => attack.id === "sigsys")?.forbidden_syscalls ?? [];
  const forbidden = new Set([...NETWORK_SYSCALLS, ...ESCAPE_SYSCALLS, ...sigsys]);
  for (const file of files) {
    const text = readFileSync(join(root, "deploy/nsjail/kafel", file), "utf8");
    const parsed = parsePolicyText(file, text);
    errors.push(...parsed.errors);
    const policy = parsed.policy;
    if (policy === null) continue;
    errors.push(...onePolicyErrors(policy, known, forbidden));
  }
  return errors;
}

function onePolicyErrors(policy: ParsedPolicy, known: Set<string> | null, forbidden: ReadonlySet<string>): string[] {
  const errors: string[] = [];
  const ipc = IPC_SYSCALL_ALLOWLIST[policy.file] ?? [];
  for (const token of [...policy.allowed, ...policy.denied]) {
    if (known !== null && !known.has(token) && !policy.defined.includes(token)) {
      errors.push(`deploy/nsjail/kafel/${policy.file} names syscall ${token}, which the bundled Kafel table does not define`);
    }
  }
  for (const allowed of policy.allowed) {
    if (ipc.includes(allowed)) continue;
    if (forbidden.has(allowed)) errors.push(`deploy/nsjail/kafel/${policy.file} allows forbidden syscall ${allowed}`);
    else if (TREE_SITTER.test(allowed)) errors.push(`deploy/nsjail/kafel/${policy.file} allows escape or network syscall ${allowed}`);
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
      if (!config.includes('envar: "PATH=')) errors.push(`${family.id} ${phase} config drops PATH while keep_env is false`);
      const writable = config.split("\n").filter((line) => line.includes("mount {") && line.includes("rw: true"));
      if (writable.length !== 1 || !writable[0]?.includes("dst: \"/work\"")) errors.push(`${family.id} ${phase} config makes a path other than /work writable`);
      if (!config.includes("rlimit_nproc_type: VALUE")) errors.push(`${family.id} ${phase} config leaves rlimit_nproc on its SOFT default`);
      const addressSpaceMiB = phase === "compile" ? matrix.limits.compile_memory_limit_mb : matrix.limits.memory_limit_mb;
      if (!config.includes(`rlimit_as: ${addressSpaceMiB}\n`)) errors.push(`${family.id} ${phase} config does not cap the address space at ${addressSpaceMiB} MiB`);
      const fileSizeMiB = Math.ceil((phase === "compile" ? matrix.limits.max_binary_bytes : matrix.limits.output_limit_bytes) / BYTES_PER_MIB);
      if (!config.includes(`rlimit_fsize: ${fileSizeMiB}\n`)) errors.push(`${family.id} ${phase} config does not cap file size at ${fileSizeMiB} MiB`);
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
      `${policyFiles(root).length} Kafel policies are default-deny and never allow network egress, escape, ptrace or symlink syscalls; ` +
      "rendered configs keep clone_newnet, a read-only rootfs and enforce the rlimits",
  );
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
