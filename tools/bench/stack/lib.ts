import { spawnSync } from "node:child_process";
import {
  copyFileSync,
  existsSync,
  mkdtempSync,
  mkdirSync,
  readFileSync,
  realpathSync,
  rmSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const STACK_DIR = dirname(fileURLToPath(import.meta.url));
export const ROOT = resolve(STACK_DIR, "../../..");

export class PreconditionError extends Error {}

export interface RunOptions {
  input?: string;
  env?: Record<string, string>;
  cwd?: string;
  timeoutMs?: number;
}

export interface RunResult {
  exitCode: number;
  stdout: string;
  stderr: string;
}

export function run(command: string, args: string[], options: RunOptions = {}): RunResult {
  const result = spawnSync(command, args, {
    cwd: options.cwd ?? ROOT,
    encoding: "utf8",
    input: options.input,
    env: { ...process.env, ...options.env },
    maxBuffer: 32 * 1024 * 1024,
    timeout: options.timeoutMs,
  });
  if (result.error !== undefined) {
    const code = (result.error as NodeJS.ErrnoException).code;
    if (code === "ENOENT") {
      throw new PreconditionError(`${command} is not installed or not on PATH`);
    }
    throw new Error(`${command} could not run: ${result.error.message}`);
  }
  return { exitCode: result.status ?? 1, stdout: result.stdout ?? "", stderr: result.stderr ?? "" };
}

export function envFile(): string {
  const path = process.env.CMS_PROOF_ENV_FILE ?? join(ROOT, "deploy/.env");
  if (!existsSync(path)) {
    throw new PreconditionError(`operator env file ${path} is missing`);
  }
  return path;
}

let cachedEnv: Map<string, string> | undefined;

export function readEnv(): Map<string, string> {
  if (cachedEnv !== undefined) {
    return cachedEnv;
  }
  const values = new Map<string, string>();
  for (const raw of readFileSync(envFile(), "utf8").split(/\r?\n/)) {
    const line = raw.trim();
    if (line === "" || line.startsWith("#")) {
      continue;
    }
    const withoutExport = line.startsWith("export ") ? line.slice(7).trim() : line;
    const equals = withoutExport.indexOf("=");
    if (equals <= 0) {
      continue;
    }
    const key = withoutExport.slice(0, equals).trim();
    let value = withoutExport.slice(equals + 1).trim();
    if (
      value.length >= 2 &&
      ((value.startsWith('"') && value.endsWith('"')) ||
        (value.startsWith("'") && value.endsWith("'")))
    ) {
      value = value.slice(1, -1);
    }
    values.set(key, value);
  }
  cachedEnv = values;
  return values;
}

export function envValue(key: string, fallback: string): string {
  const value = readEnv().get(key);
  return value === undefined || value === "" ? fallback : value;
}

export function envRequired(key: string): string {
  const value = readEnv().get(key);
  if (value === undefined || value === "") {
    throw new PreconditionError(`operator env file ${envFile()} has no value for ${key}`);
  }
  return value;
}

export function compose(args: string[], options: RunOptions = {}): RunResult {
  const composeArgs = [
    "compose",
    "--env-file",
    envFile(),
    ...composeFiles().flatMap((file) => ["-f", file]),
    ...args,
  ];
  return run("docker", composeArgs, options);
}

function composeFiles(): string[] {
  const files = [join(ROOT, "deploy/docker-compose.yml")];
  const apmOverlay = join(ROOT, "deploy/docker-compose.apm.yml");
  if (existsSync(apmOverlay)) {
    files.push(apmOverlay);
  }
  const extra = process.env.CMS_PROOF_COMPOSE_EXTRA ?? "";
  for (const item of extra.split(":")) {
    const trimmed = item.trim();
    if (trimmed === "") {
      continue;
    }
    const path = trimmed.startsWith("/") ? trimmed : resolve(ROOT, trimmed);
    if (!existsSync(path)) {
      throw new PreconditionError(`compose override ${path} from CMS_PROOF_COMPOSE_EXTRA is missing`);
    }
    files.push(path);
  }
  return files;
}

export function composeExec(
  service: string,
  args: string[],
  options: RunOptions = {},
): RunResult {
  const envFlags = Object.entries(options.env ?? {}).flatMap(([key, value]) => [
    "-e",
    `${key}=${value}`,
  ]);
  return compose(["exec", "-T", ...envFlags, service, ...args], options);
}

export function docker(args: string[], options: RunOptions = {}): RunResult {
  return run("docker", args, options);
}

export function requireDocker(): void {
  const result = docker(["info"], { timeoutMs: 15000 });
  if (result.exitCode !== 0) {
    throw new PreconditionError(
      `docker daemon is not reachable: ${(result.stderr || result.stdout).trim().slice(0, 200)}`,
    );
  }
}

export function requireCommand(name: string): string {
  const path = Bun.which(name);
  if (path === null) {
    throw new PreconditionError(`${name} is not installed or not on PATH`);
  }
  return path;
}

export function serviceContainer(service: string): string {
  const result = compose(["ps", "-a", "-q", service]);
  const container = result.stdout.trim().split(/\s+/)[0] ?? "";
  if (result.exitCode !== 0 || container === "") {
    throw new PreconditionError(
      `compose service ${service} has no container; boot the stack before running the proof`,
    );
  }
  return container;
}

export function serviceExitCode(service: string): number | null {
  const container = serviceContainer(service);
  const result = docker(["inspect", "-f", "{{.State.ExitCode}}", container]);
  const code = Number.parseInt(result.stdout.trim(), 10);
  return result.exitCode === 0 && Number.isFinite(code) ? code : null;
}

export function serviceImage(service: string): string {
  const container = serviceContainer(service);
  const result = docker(["inspect", "-f", "{{.Image}}", container]);
  const image = result.stdout.trim();
  if (result.exitCode !== 0 || image === "") {
    throw new PreconditionError(`cannot resolve the image of compose service ${service}`);
  }
  return image;
}

export function stackNetwork(suffix: string): string {
  const container = serviceContainer("database");
  const result = docker([
    "inspect",
    "-f",
    "{{range $name, $_ := .NetworkSettings.Networks}}{{println $name}}{{end}}",
    container,
  ]);
  const networks = result.stdout
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line !== "");
  const network = networks.find((line) => line.endsWith(`_${suffix}`));
  if (result.exitCode !== 0 || network === undefined) {
    throw new PreconditionError(
      `cannot find the compose ${suffix} network on database (networks: ${networks.join(", ")})`,
    );
  }
  return network;
}

export function composeVolume(name: string): string {
  const container = serviceContainer("database");
  const result = docker([
    "inspect",
    "-f",
    "{{index .Config.Labels \"com.docker.compose.project\"}}",
    container,
  ]);
  const project = result.stdout.trim();
  if (result.exitCode !== 0 || project === "") {
    throw new PreconditionError("cannot resolve the compose project name from database");
  }
  return `${project}_${name}`;
}

export interface NetworkBunOptions {
  env?: Record<string, string>;
  copyFiles?: { source: string; name: string }[];
  groups?: string[];
  network?: string;
  mounts?: { source: string; target: string; readOnly?: boolean }[];
  timeoutMs?: number;
}

export interface NetworkBunResult extends RunResult {
  workDir: string;
}

export function runBunOnNetwork(
  scriptArgs: string[],
  options: NetworkBunOptions = {},
): NetworkBunResult {
  const image = serviceImage("gateway");
  const network = options.network ?? stackNetwork("data-net");
  const bun = realpathSync(Bun.which("bun") ?? process.execPath);
  const workDir = mkdtempSync(join(tmpdir(), "cms-stack-net-"));
  for (const file of options.copyFiles ?? []) {
    copyFileSync(file.source, join(workDir, file.name));
  }
  const uid = typeof process.getuid === "function" ? process.getuid() : 0;
  const gid = typeof process.getgid === "function" ? process.getgid() : 0;
  const envKeys = Object.keys(options.env ?? {});
  const args = [
    "run",
    "--rm",
    "--network",
    network,
    "--user",
    `${uid}:${gid}`,
    ...(options.groups ?? []).flatMap((group) => ["--group-add", group]),
    "-v",
    `${ROOT}:/stack:ro`,
    "-v",
    `${bun}:/opt/bun:ro`,
    "-v",
    `${workDir}:/tmp:rw`,
    ...(options.mounts ?? []).flatMap((mount) => [
      "-v",
      `${mount.source}:${mount.target}${mount.readOnly === true ? ":ro" : ""}`,
    ]),
    "-e",
    "HOME=/tmp",
    "-e",
    "TMPDIR=/tmp",
    "-e",
    "BUN_INSTALL_CACHE_DIR=/tmp/bun",
    ...envKeys.flatMap((key) => ["-e", key]),
    "--entrypoint",
    "/opt/bun",
    image,
    "run",
    ...scriptArgs,
  ];
  const result = run("docker", args, { env: options.env, timeoutMs: options.timeoutMs });
  rmSync(workDir, { recursive: true, force: true });
  return { ...result, workDir };
}

export function psql(db: string, sql: string): string {
  const user = envValue("POSTGRES_USER", "cmslearn");
  const password = envRequired("POSTGRES_PASSWORD");
  const result = composeExec(
    "database",
    [
      "psql",
      "-X",
      "-q",
      "-A",
      "-t",
      "-F",
      "\t",
      "-v",
      "ON_ERROR_STOP=1",
      "-U",
      user,
      "-h",
      "127.0.0.1",
      "-d",
      db,
      "-f",
      "-",
    ],
    {
      input: sql,
      env: {
        PGPASSWORD: password,
        PGSSLMODE: "verify-full",
        PGSSLROOTCERT: "/var/lib/cms-learn/tls/current/ca.crt",
      },
    },
  );
  if (result.exitCode !== 0) {
    const detail = (result.stderr || result.stdout).trim().replace(/\s+/g, " ").slice(0, 500);
    throw new Error(`psql ${db} failed: ${detail}`);
  }
  return result.stdout;
}

export function psqlJson<T>(db: string, sql: string): T {
  const text = psql(db, sql).trim();
  if (text === "") {
    throw new Error(`psql ${db} returned no JSON row`);
  }
  return JSON.parse(text) as T;
}

export function sqlText(value: string): string {
  return `'${value.replaceAll("'", "''")}'`;
}

export interface CheckRow {
  name: string;
  ok: boolean;
  evidence: string;
}

export class Checks {
  readonly rows: CheckRow[] = [];

  ok(name: string, evidence: string): void {
    this.record(name, true, evidence);
  }

  fail(name: string, evidence: string): void {
    this.record(name, false, evidence);
  }

  record(name: string, ok: boolean, evidence: string): void {
    this.rows.push({ name, ok, evidence });
    console.log(`  [${ok ? "ok" : "!!"}] ${name} - ${evidence}`);
  }

  finish(title: string): number {
    const failed = this.rows.filter((row) => !row.ok);
    const passed = this.rows.length - failed.length;
    console.log(`${title}: ${passed}/${this.rows.length} check(s) passed, ${failed.length} failed`);
    return failed.length === 0 ? 0 : 1;
  }
}

export function utcStamp(): string {
  return new Date().toISOString().replace(/[-:]/g, "").replace(/\.\d+Z$/, "Z");
}

export function scratchDir(title: string): string {
  const base = process.env.CMS_PROOF_OUT ?? join(tmpdir(), `cms-learn-${title}`);
  const dir = join(base, `${utcStamp()}-${process.pid}`);
  mkdirSync(dir, { recursive: true });
  return dir;
}

export async function main(entry: () => Promise<number>): Promise<void> {
  try {
    process.exitCode = await entry();
  } catch (error) {
    if (error instanceof PreconditionError) {
      console.error(`stack BLOCKED: ${error.message}`);
      process.exitCode = 2;
      return;
    }
    console.error(`stack FAILED: ${error instanceof Error ? error.message : String(error)}`);
    process.exitCode = 1;
  }
}
