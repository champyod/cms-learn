import { readFileSync } from "node:fs";
import { join } from "node:path";

const BYTES_PER_MIB = 1024 * 1024;
const MILLIS_PER_SECOND = 1000;
const CGROUP_CPU_MS_PER_SECOND = 1000;

export type Phase = "compile" | "run";

export interface MatrixLimits {
  rootfs_source: string;
  rootfs_target: string;
  workdir: string;
  clone_newnet: boolean;
  rlimit_nproc: number;
  run_process_limit: number;
  rlimit_nofile: number;
  compile_time_limit_ms: number;
  compile_memory_limit_mb: number;
  run_time_limit_ms: number;
  run_time_grace_ms: number;
  memory_limit_mb: number;
  output_limit_bytes: number;
  max_binary_bytes: number;
  max_cpus: number;
}

export interface MatrixFamily {
  id: string;
  label: string;
  manifest_language: string;
  probe: string;
  toolchain: readonly string[];
}

export interface MatrixAttack {
  id: string;
  mode: string;
  expect: string;
  forbidden_syscalls: readonly string[];
  description: string;
}

export interface Matrix {
  schema_version: number;
  matrix_version: string;
  description: string;
  limits: MatrixLimits;
  families: readonly MatrixFamily[];
  attacks: readonly MatrixAttack[];
}

export interface LanguageProfile {
  id: string;
  kind: string;
  source_filename: string;
  binary_name: string;
  compile_argv: readonly string[];
  run_argv: readonly string[];
  kafel_compile: string;
  kafel_run: string;
}

interface Manifest {
  limits: {
    rootfs_source: string;
    rootfs_target: string;
    workdir: string;
    read_only_rootfs: boolean;
    writable_workdir: boolean;
    clone_newnet: boolean;
    rlimit_nproc: number;
    rlimit_nofile: number;
  };
  languages: readonly LanguageProfile[];
}

export interface SandboxSpec {
  name: string;
  executable: string;
  arguments: readonly string[];
  config: string;
  executableInsideSandbox: string;
  argumentsInsideSandbox: readonly string[];
}

const readJson = <T>(path: string): T => JSON.parse(readFileSync(path, "utf8")) as T;
const quote = (text: string): string => JSON.stringify(text);
const ceilSeconds = (ms: number): number => Math.ceil(ms / MILLIS_PER_SECOND);
const mebibytes = (bytes: number): number => Math.max(1, Math.ceil(bytes / BYTES_PER_MIB));

export function loadMatrix(root: string): Matrix {
  return readJson<Matrix>(join(root, "tools/bench/security-matrix/matrix.json"));
}

export function loadManifest(root: string): Manifest {
  return readJson<Manifest>(join(root, "deploy/nsjail/languages.json"));
}

export function familyProfile(matrix: Matrix, manifest: Manifest, familyId: string): { family: MatrixFamily; profile: LanguageProfile } {
  const family = matrix.families.find((entry) => entry.id === familyId);
  if (family === undefined) throw new Error(`no family "${familyId}" in matrix.json`);
  const profile = manifest.languages.find((entry) => entry.id === family.manifest_language);
  if (profile === undefined) throw new Error(`family "${familyId}" names manifest language "${family.manifest_language}", which is not in deploy/nsjail/languages.json`);
  return { family, profile };
}

export function kafelPolicy(root: string, fileName: string): string {
  return readFileSync(join(root, "deploy/nsjail/kafel", fileName), "utf8");
}

function substitute(argv: readonly string[], profile: LanguageProfile, workdir: string, scratchDir: string): string[] {
  const binary = `${workdir}/${profile.binary_name}`;
  return argv.map((arg) =>
    arg
      .replaceAll("{output}", binary)
      .replaceAll("{binary}", binary)
      .replaceAll("{source}", `${workdir}/${profile.source_filename}`)
      .replaceAll("{workdir}", workdir)
      .replaceAll("{probe}", scratchDir),
  );
}

function resolveExecutable(token: string, tools: Readonly<Record<string, string>>): string {
  const resolved = tools[token];
  if (resolved === undefined || !resolved.startsWith("/")) {
    throw new Error(`tool "${token}" needs an absolute host path so nsjail can execute it inside the read-only rootfs`);
  }
  return resolved;
}

function renderConfig(name: string, spec: {
  workdir: string;
  scratchDir: string;
  limits: { addressSpace: number; processes: number; fileSize: number; openFiles: number; cpuSeconds: number; wallSeconds: number; memoryBytes: number; maxCpus: number };
  seccomp: string;
}): string {
  const lines = [
    `name: ${quote(name)}`,
    "mode: ONCE",
    'hostname: "cms-jail"',
    `cwd: ${quote(spec.workdir)}`,
    "clone_newnet: true",
    "clone_newuser: true",
    'uidmap { inside_id: "99999" outside_id: "" count: 1 }',
    'gidmap { inside_id: "99999" outside_id: "" count: 1 }',
    "clone_newns: true",
    "clone_newpid: true",
    "clone_newipc: true",
    "clone_newuts: true",
    "clone_newcgroup: true",
    "keep_env: false",
    // keep_env drops the toolchain environment; compilers still need PATH, a writable TMPDIR and HOME.
    `envar: "PATH=/usr/local/bin:/usr/bin:/bin"`,
    `envar: "TMPDIR=${spec.workdir}"`,
    `envar: "HOME=${spec.workdir}"`,
    `mount { src: "/" dst: "/" is_bind: true rw: false }`,
    `mount { src: ${quote(spec.scratchDir)} dst: ${quote(spec.workdir)} is_bind: true rw: true }`,
    // nsjail reads rlimit_as and rlimit_fsize in MiB, and applies rlimit_nproc only under the VALUE type.
    `rlimit_as: ${mebibytes(spec.limits.addressSpace)}`,
    `rlimit_nproc: ${spec.limits.processes}`,
    "rlimit_nproc_type: VALUE",
    `rlimit_fsize: ${mebibytes(spec.limits.fileSize)}`,
    `rlimit_nofile: ${spec.limits.openFiles}`,
    `rlimit_cpu: ${spec.limits.cpuSeconds}`,
    `time_limit: ${spec.limits.wallSeconds}`,
    `max_cpus: ${spec.limits.maxCpus}`,
    "use_cgroupv2: true",
    `cgroup_mem_max: ${spec.limits.memoryBytes}`,
    `cgroup_pids_max: ${spec.limits.processes}`,
    `cgroup_cpu_ms_per_sec: ${CGROUP_CPU_MS_PER_SECOND}`,
    `seccomp_string: ${quote(spec.seccomp)}`,
    "",
  ];
  return lines.join("\n");
}

export interface CellSpecs {
  family: MatrixFamily;
  profile: LanguageProfile;
  compile: SandboxSpec;
  run: SandboxSpec;
}

export function cellSpecs(root: string, familyId: string, scratchDir: string, tools: Readonly<Record<string, string>>, attackMode: string): CellSpecs {
  const matrix = loadMatrix(root);
  const manifest = loadManifest(root);
  const { family, profile } = familyProfile(matrix, manifest, familyId);
  const limits = matrix.limits;
  const workdir = limits.workdir;
  const compileArgv = substitute(profile.compile_argv, profile, workdir, scratchDir);
  const runArgv = [...substitute(profile.run_argv, profile, workdir, scratchDir), attackMode];
  const compileExec = resolveExecutable(profile.compile_argv[0] ?? "", tools);
  const runToken = profile.run_argv[0] ?? "";
  const runExec = runToken.startsWith("{") ? runToken.replaceAll("{binary}", `${workdir}/${profile.binary_name}`) : resolveExecutable(runToken, tools);
  const runArgs = runArgv.slice(1);
  const compileConfig = renderConfig(`${family.id}-compile`, {
    workdir,
    scratchDir,
    limits: {
      addressSpace: limits.compile_memory_limit_mb * BYTES_PER_MIB,
      processes: limits.rlimit_nproc,
      fileSize: limits.max_binary_bytes,
      openFiles: limits.rlimit_nofile,
      cpuSeconds: ceilSeconds(limits.compile_time_limit_ms) + 1,
      wallSeconds: ceilSeconds(limits.compile_time_limit_ms),
      memoryBytes: limits.compile_memory_limit_mb * BYTES_PER_MIB,
      maxCpus: limits.max_cpus,
    },
    seccomp: kafelPolicy(root, profile.kafel_compile),
  });
  const runConfig = renderConfig(`${family.id}-run`, {
    workdir,
    scratchDir,
    limits: {
      addressSpace: limits.memory_limit_mb * BYTES_PER_MIB,
      processes: Math.min(limits.rlimit_nproc, limits.run_process_limit),
      fileSize: limits.output_limit_bytes,
      openFiles: limits.rlimit_nofile,
      cpuSeconds: ceilSeconds(limits.run_time_limit_ms) + 1,
      wallSeconds: ceilSeconds(limits.run_time_limit_ms),
      memoryBytes: limits.memory_limit_mb * BYTES_PER_MIB,
      maxCpus: limits.max_cpus,
    },
    seccomp: kafelPolicy(root, profile.kafel_run),
  });
  return {
    family,
    profile,
    compile: { name: `${family.id}-compile`, executable: compileExec, arguments: compileArgv.slice(1), config: compileConfig, executableInsideSandbox: compileExec, argumentsInsideSandbox: compileArgv.slice(1) },
    run: { name: `${family.id}-run`, executable: runExec, arguments: runArgs, config: runConfig, executableInsideSandbox: runExec, argumentsInsideSandbox: runArgs },
  };
}
