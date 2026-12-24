import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative, sep } from "node:path";

interface ServiceContract {
  service: string;
  database: string;
  migrator: string;
  app: string;
  connection_limit: number;
  statement_timeout: string;
}

interface Manifest {
  databases: readonly ServiceContract[];
  audit_writer: { role: string; connection_limit: number };
  streams: readonly string[];
  nats_headers: readonly string[];
  mtls: { cert_ttl_hours: number; reload: string; docker_sock: boolean };
  valkey: { maxmemory_policy: string; namespaces: Readonly<Record<string, number>> };
  garage: { s3_api_port: number; bucket: string };
}

const SPEC_STREAMS = [
  "CMS_JUDGE_JOBS", "CMS_JUDGE_EVENTS", "CMS_CONTROL_EVENTS", "CMS_DOMAIN_EVENTS",
  "CMS_GENERATOR_JOBS", "CMS_GENERATOR_CANCEL", "CMS_DLQ",
];
const SPEC_HEADERS = ["Nats-Msg-Id", "traceparent", "x-request-id", "x-cms-proto-type"];
const SPEC_NAMESPACES: Record<string, number> = {
  "bank.task": 300, "bank.track": 300, "control.snapshot": 300, "auth.jwks": 3600, "classroom.meta": 300,
};

function loadManifest(root: string): Manifest | null {
  const text = read(root, "tools/bench/e2e/manifest.json");
  if (text === null) return null;
  try {
    return JSON.parse(text) as Manifest;
  } catch {
    return null;
  }
}

function manifestErrors(root: string): string[] {
  const manifest = loadManifest(root);
  if (manifest === null) return ["tools/bench/e2e/manifest.json is missing or not valid JSON"];
  const errors: string[] = [];
  const databases = manifest.databases.map((entry) => entry.database).sort();
  const expected = ["cms_auth", "cms_bank", "cms_classroom", "cms_control", "cms_generator", "cms_submission"];
  if (databases.join(",") !== expected.join(",")) errors.push(`e2e manifest databases are ${databases.join(",")}, backend-spec requires the six logical databases`);
  if (manifest.mtls.cert_ttl_hours !== 24) errors.push("e2e manifest must pin the step-ca leaf certificate TTL at 24h");
  if (manifest.mtls.docker_sock) errors.push("e2e manifest must keep docker.sock out of application containers");
  if (manifest.valkey.maxmemory_policy !== "allkeys-lfu") errors.push("e2e manifest must require Valkey maxmemory-policy allkeys-lfu");
  for (const [namespace, ttl] of Object.entries(SPEC_NAMESPACES)) {
    if (manifest.valkey.namespaces[namespace] !== ttl) errors.push(`e2e manifest namespace ${namespace} TTL is ${manifest.valkey.namespaces[namespace] ?? "missing"}, backend-spec requires ${ttl}s`);
  }
  if (manifest.garage.s3_api_port !== 3900) errors.push("e2e manifest must pin the Garage S3 API port at 3900");
  return errors;
}

function read(root: string, path: string): string | null {
  const full = join(root, path);
  return existsSync(full) ? readFileSync(full, "utf8") : null;
}

function walk(root: string, dir: string, filter: (path: string) => boolean): string[] {
  const base = join(root, dir);
  if (!existsSync(base)) return [];
  const found: string[] = [];
  const visit = (current: string): void => {
    for (const entry of readdirSync(current, { withFileTypes: true })) {
      const path = join(current, entry.name);
      if (entry.isDirectory()) visit(path);
      else if (filter(path)) found.push(relative(root, path).split(sep).join("/"));
    }
  };
  visit(base);
  return found.sort();
}

function deployFiles(root: string): string[] {
  return walk(root, "deploy", (path) => statSync(path).isFile()).filter((path) => /\.(ya?ml|json|sh|conf|toml|env|example|md)$/.test(path) || path.includes(".env"));
}

function databaseErrors(root: string): string[] {
  const errors: string[] = [];
  const roles = read(root, "deploy/postgres/roles.sql");
  if (roles === null) return ["deploy/postgres/roles.sql is missing"];
  const code = roles.split("\n").filter((line) => !line.trim().startsWith("--")).join("\n");
  const manifest = loadManifest(root);
  const databases = manifest?.databases ?? [];
  if (databases.length === 0) errors.push("e2e manifest lists no databases, so roles.sql cannot be checked against it");
  for (const service of databases) {
    const app = new RegExp(`CREATE ROLE ${service.app} WITH LOGIN PASSWORD :'[a-z_]+' CONNECTION LIMIT ${service.connection_limit} `).test(code);
    if (!app) errors.push(`deploy/postgres/roles.sql does not create ${service.app} with CONNECTION LIMIT ${service.connection_limit}`);
    if (!new RegExp(`CREATE ROLE ${service.migrator} WITH LOGIN PASSWORD :'[a-z_]+' CONNECTION LIMIT `).test(code)) errors.push(`deploy/postgres/roles.sql does not create migrator ${service.migrator}`);
    if (!new RegExp(`CREATE DATABASE ${service.database} OWNER ${service.migrator} `).test(code)) errors.push(`deploy/postgres/roles.sql does not create database ${service.database} owned by ${service.migrator}`);
    if (!new RegExp(`GRANT CONNECT ON DATABASE ${service.database} TO ${service.migrator}, ${service.app}`).test(code)) errors.push(`deploy/postgres/roles.sql does not grant CONNECT on ${service.database} only to its migrator and app role`);
    for (const setting of ["statement_timeout", "idle_in_transaction_session_timeout", "lock_timeout"]) {
      if (!new RegExp(`ALTER ROLE ${service.app} SET ${setting} = `).test(code)) errors.push(`deploy/postgres/roles.sql sets no ${setting} on ${service.app}`);
    }
    const migrations = walk(root, `services/${service.service}/migrations`, (path) => path.endsWith(".sql"));
    if (migrations.length === 0) errors.push(`services/${service.service}/migrations holds no forward migration for ${service.database}`);
    if (migrations.every((path) => !path.endsWith("0001_init.sql"))) errors.push(`services/${service.service}/migrations has no 0001_init.sql`);
  }
  if (!/CREATE ROLE cms_control_audit_writer WITH LOGIN PASSWORD :'[a-z_]+' CONNECTION LIMIT 4 /.test(code)) errors.push("deploy/postgres/roles.sql does not create cms_control_audit_writer with CONNECTION LIMIT 4");
  if (!/REVOKE ALL ON DATABASE cms_auth FROM PUBLIC;/.test(code)) errors.push("deploy/postgres/roles.sql does not revoke PUBLIC database access");
  if (/CREATE ROLE cms_(gateway|judge)/.test(code)) errors.push("deploy/postgres/roles.sql gives gateway or judge a PostgreSQL role; both hold zero DB credentials");
  if (/ALTER DEFAULT PRIVILEGES[^;]*GRANT/i.test(code)) errors.push("deploy/postgres/roles.sql carries a blanket ALTER DEFAULT PRIVILEGES GRANT");
  return errors;
}

interface Stream { name: string; discard?: string; allow_rollup_hdrs?: boolean; retention?: string; subjects?: string[] }

function natsErrors(root: string): string[] {
  const text = read(root, "deploy/nats/streams.json");
  if (text === null) return ["deploy/nats/streams.json is missing"];
  let document: { wire_framing?: { required_headers?: string[] }; streams?: Stream[] };
  try {
    document = JSON.parse(text) as typeof document;
  } catch (error) {
    return [`deploy/nats/streams.json is not valid JSON: ${error instanceof Error ? error.message : String(error)}`];
  }
  const errors: string[] = [];
  const headers = document.wire_framing?.required_headers ?? [];
  for (const header of SPEC_HEADERS) if (!headers.includes(header)) errors.push(`deploy/nats/streams.json does not require NATS header ${header}`);
  const streams = document.streams ?? [];
  const names = streams.map((stream) => stream.name);
  for (const required of SPEC_STREAMS) if (!names.includes(required)) errors.push(`deploy/nats/streams.json defines no stream ${required}`);
  for (const extra of names) if (!SPEC_STREAMS.includes(extra)) errors.push(`deploy/nats/streams.json defines unknown stream ${extra}`);
  for (const name of ["CMS_JUDGE_JOBS", "CMS_GENERATOR_JOBS"]) {
    const stream = streams.find((entry) => entry.name === name);
    if (stream !== undefined && (stream.discard !== "new" || stream.retention !== "workqueue")) errors.push(`${name} must be a workqueue with discard new`);
  }
  const control = streams.find((entry) => entry.name === "CMS_CONTROL_EVENTS");
  if (control !== undefined && control.allow_rollup_hdrs !== false) errors.push("CMS_CONTROL_EVENTS must set allow_rollup_hdrs false");
  const judgeEvents = streams.find((entry) => entry.name === "CMS_JUDGE_EVENTS");
  if (judgeEvents !== undefined && !(judgeEvents.subjects ?? []).some((subject) => subject.startsWith("cms.judge.events."))) errors.push("CMS_JUDGE_EVENTS does not route cms.judge.events.<job_kind>.<job_id>");
  return errors;
}

function deployServiceErrors(root: string): string[] {
  const manifest = loadManifest(root);
  const errors: string[] = [];
  const files = deployFiles(root);
  const codeFiles = files.filter((file) => /\.(ya?ml|conf|env|example|sh|toml|json)$/.test(file) || file.includes(".env"));
  let stepCa = false;
  let certTtl = false;
  let valkeyImage = false;
  let valkeyPolicy = false;
  let garage = false;
  let natsImage = false;
  for (const file of files) {
    const text = read(root, file) ?? "";
    const active = text.split("\n").filter((line) => !line.trim().startsWith("#") && !line.trim().startsWith("//")).join("\n");
    if (codeFiles.includes(file) && /docker\.sock/.test(active)) errors.push(`${file} references docker.sock; application containers never mount the daemon socket`);
    if (/step-ca|smallstep/.test(active)) stepCa = true;
    if (/maxTLSCertDuration["']?\s*[:=]\s*["']24h/.test(active)) certTtl = true;
    if (codeFiles.includes(file) && /allkeys-lfu/.test(active)) valkeyPolicy = true;
    if (/valkey/i.test(active)) {
      if (/valkey[^:\n]*:\S+/.test(active) || /image:\s*\S*valkey/i.test(active)) valkeyImage = true;
    }
    if (/garage/i.test(active) && /image:|garage:/i.test(active)) garage = true;
    if (/nats-server|nats:\S+|nats:latest|nats:2\./i.test(active)) natsImage = true;
  }
  if (!stepCa) errors.push("deploy/ configures no step-ca service or config: the 24h mTLS peer PKI is missing");
  if (!certTtl) errors.push("deploy/ configures no 24h certificate TTL (maxTLSCertDuration 24h) for step-ca");
  if (!natsImage) errors.push("deploy/ defines no NATS JetStream service for the stream topology in deploy/nats/streams.json");
  if (!valkeyImage) errors.push("deploy/ defines no Valkey service");
  if (!valkeyPolicy) errors.push(`deploy/ configures no Valkey maxmemory-policy ${manifest?.valkey.maxmemory_policy ?? "allkeys-lfu"}`);
  if (!garage) errors.push("deploy/ defines no Garage S3 object store service");
  return errors;
}

function main(argv: readonly string[]): number {
  const index = argv.indexOf("--root");
  const root = index >= 0 && argv[index + 1] !== undefined ? argv[index + 1] : process.cwd();
  const errors = [...manifestErrors(root), ...databaseErrors(root), ...natsErrors(root), ...deployServiceErrors(root)];
  if (errors.length > 0) {
    console.error("e2e contract FAILED");
    for (const error of errors) console.error(`  - ${error}`);
    return 1;
  }
  console.log("  contract holds: 6 logical databases with least-privilege roles, 7 NATS JetStream streams, step-ca 24h mTLS with zero docker.sock, Valkey allkeys-lfu with 5 namespaces, Garage S3");
  return 0;
}

if (import.meta.main) process.exitCode = main(process.argv.slice(2));
