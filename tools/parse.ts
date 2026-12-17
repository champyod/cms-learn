#!/usr/bin/env bun
// The parse helper the shell gates call: reads TOML, YAML, JSON and .env files with bun's built-ins and
// either prints a value a gate compares or asserts a fact the shell cannot express. Every subcommand
// exits non-zero with its message, never with a fallback.
import { existsSync, readdirSync, realpathSync } from "node:fs";
import { join } from "node:path";
type J = Record<string, unknown>;
type Handler = { paths: unknown[]; dials: unknown[] };
const LOOPBACK = new Set(["127.0.0.1", "::1"]);
const CAP_ADD: Record<string, string[]> = {
  api: [], backup: [], crowdsec: [], grafana: [], "node-exporter": [], prometheus: [], proxy: [], schema: [],
  database: ["CHOWN", "DAC_OVERRIDE", "SETGID", "SETUID"],
  judge: ["CHOWN", "DAC_OVERRIDE", "FOWNER", "NET_ADMIN", "SETGID", "SETUID", "SYS_ADMIN", "SYS_CHROOT"],
  objects: ["SETGID", "SETUID"],
};
const WRITABLE_PATHS: Record<string, string[]> = {
  api: ["/tmp"], backup: ["/backups", "/tmp"], crowdsec: ["/etc/crowdsec", "/tmp", "/var/lib/crowdsec/data"],
  database: ["/tmp", "/var/lib/postgresql/data", "/var/run/postgresql"], grafana: ["/tmp", "/var/lib/grafana"],
  judge: ["/run/isolate", "/sys/fs/cgroup", "/tmp", "/var/lib/cms-learn/work", "/var/lib/isolate"],
  "node-exporter": [], objects: ["/data", "/tmp"], prometheus: ["/prometheus", "/tmp"],
  proxy: ["/config", "/data", "/tmp", "/var/log/caddy"], schema: ["/tmp"],
};
const ENV_VALUES: Record<string, string> = {
  DOMAIN: "learn.example.com", ACME_EMAIL: "ops@example.com", TAG: "test",
  POSTGRES_PASSWORD: "gate-only-password", GRAFANA_PASSWORD: "gate-only-grafana", CROWDSEC_API_KEY: "gate-only-key",
  AGE_PUBLIC_KEY: "age1gateonlygateonlygateonlygateonlygateonlygateonly",
  // The gate's throwaway .env, never a tracked file: the stack must refuse without these, so the gate
  // supplies values to prove it starts once they exist.
  CMSLEARN_S3_ACCESS_KEY_ID: "gate-only-access-key", CMSLEARN_S3_SECRET_ACCESS_KEY: "gate-only-secret-key",
};
const CREDENTIAL_URL = /:\/\/[^/@\s:]+:[^/@\s]+@/; const CREDENTIAL_JOBS: Record<string, string> = { api: "api_db_password", judge: "judge_db_password", schema: "owner_db_password", backup: "owner_db_password" };
const BUILT_SUFFIX = "$" + "{TAG:-dev}";
const fail = (message: string): never => { console.error(message); process.exit(1); };
const isRecord = (value: unknown): value is J => typeof value === "object" && value !== null && !Array.isArray(value); const jsonFile = async (path: string): Promise<unknown> => JSON.parse(await Bun.file(path).text());
const yamlFile = async (path: string): Promise<unknown> => Bun.YAML.parse(await Bun.file(path).text()); const textFile = (path: string): Promise<string> => Bun.file(path).text();
const listOf = (value: unknown): unknown[] => (Array.isArray(value) ? value : []); const serviceOf = (services: J, name: string): J => (isRecord(services[name]) ? (services[name] as J) : {});
const servicesOf = (cfg: J): J => (isRecord(cfg.services) ? (cfg.services as J) : {});
const envOf = (services: J, name: string): J => { const raw = serviceOf(services, name).environment; return isRecord(raw) ? raw : {}; };
const arg = (args: string[], index: number, name: string): string => args[index] ?? fail("parse: missing argument " + name);
function reportErrors(errors: string[]): void {
  if (errors.length === 0) return; console.error("deploy gate FAILED:");
  for (const error of errors) console.error("  - " + error); process.exit(1);
}
function isLoopback(address: string): boolean {
  if (address === "0.0.0.0" || address === "::") return false; if (address.includes(":")) return address.toLowerCase() === "::1" || /^0{0,4}:0{0,4}:0{0,4}:0{0,4}:0{0,4}:0{0,4}:0{0,4}:0*1$/.test(address.toLowerCase());
  const parts = address.split(".").map(Number); return parts.length === 4 && parts[0] === 127 && parts.every((part) => Number.isInteger(part) && part >= 0 && part <= 255);
}
function exposureErrors(services: J): string[] {
  const errors: string[] = [];
  for (const name of Object.keys(services)) {
    const svc = serviceOf(services, name);
    for (const raw of listOf(svc.ports)) {
      const port = isRecord(raw) ? raw : {}; const hostIp = typeof port.host_ip === "string" && port.host_ip !== "" ? port.host_ip : "0.0.0.0";
      const pub = Number(port.published ?? 0), target = Number(port.target ?? 0);
      if (name === "proxy") { if (pub !== 80 && pub !== 443) errors.push(name + " publishes unexpected port " + pub); }
      else if (!isLoopback(hostIp)) errors.push(name + " publishes " + pub + "->" + target + " on " + hostIp + " (only proxy may face the internet)"); else if (!LOOPBACK.has(hostIp)) errors.push(name + " publishes " + pub + "->" + target + " on " + hostIp + " (expected loopback)");
    }
    const image = typeof svc.image === "string" ? svc.image : ""; if (image !== "" && !image.includes("@sha256:")) {
      const last = image.slice(image.lastIndexOf("/") + 1); const tag = last.includes(":") ? last.slice(last.lastIndexOf(":") + 1) : "<none>"; if (tag === "latest" || tag === "<none>") errors.push(name + " image is not pinned: " + image);
    }
  }
  return errors;
}
function networkErrors(cfg: J, services: J): string[] {
  const errors: string[] = []; const networks = isRecord(cfg.networks) ? cfg.networks : {};
  const internal = isRecord(networks.internal) ? networks.internal : {};
  if (!internal.internal) errors.push("network 'internal' is not marked internal: true — containers would have egress"); const judge = serviceOf(services, "judge").networks; const judgeNets = isRecord(judge) ? Object.keys(judge) : [];
  for (const name of judgeNets) {
    const net = isRecord(networks[name]) ? networks[name] : {};
    if (!net.internal) errors.push("judge is attached to non-internal network '" + name + "' — a submission could reach the internet");
  }
  if (judgeNets.length === 0) errors.push("judge has no network defined"); return errors;
}
function writableTargets(svc: J): Set<string> {
  const writable = new Set<string>();
  for (const raw of listOf(svc.volumes)) { const volume = isRecord(raw) ? raw : {}; if (volume.read_only !== true) writable.add(String(volume.target ?? "")); }
  for (const mount of listOf(svc.tmpfs)) writable.add(String(mount).split(":", 1)[0]); return writable;
}
function hardeningErrors(name: string, svc: J): string[] {
  const errors: string[] = []; const needs = CAP_ADD[name] ?? []; if (svc.read_only !== true) errors.push(name + " runs on a writable root filesystem; read_only: true is the rule");
  const dropped = listOf(svc.cap_drop).map((cap) => String(cap).toUpperCase()); if (dropped.length !== 1 || dropped[0] !== "ALL") errors.push(name + " does not drop every capability: cap_drop is " + (dropped.length ? dropped.join(",") : "unset"));
  const added = new Set(listOf(svc.cap_add).map((cap) => String(cap).toUpperCase())); if (!(added.size === needs.length && [...added].every((cap) => needs.includes(cap)))) errors.push(name + " adds back " + ([...added].sort().join(", ") || "nothing") + " but its job needs " + ([...needs].sort().join(", ") || "nothing"));
  const options = listOf(svc.security_opt).map(String); if (!options.includes("no-new-privileges:true")) errors.push(name + " does not set no-new-privileges:true");
  if (name === "judge" && !options.includes("seccomp:unconfined")) errors.push("judge does not document its seccomp exception"); if (name !== "judge" && options.some((option) => option.startsWith("seccomp:"))) errors.push(name + " loosens seccomp; only the judge's sandbox has a reason");
  const deploy = isRecord(svc.deploy) ? svc.deploy : {}; const resources = isRecord(deploy.resources) ? deploy.resources : {};
  const limits = isRecord(resources.limits) ? resources.limits : {};
  for (const [field, label] of [["memory", "memory"], ["cpus", "CPU"], ["pids", "process"]] as const) {
    const value = Number(limits[field]); if (!Number.isFinite(value) || value <= 0) errors.push(name + " sets no " + label + " limit");
  }
  return errors;
}
function writableErrors(services: J): string[] {
  const errors: string[] = [];
  for (const name of Object.keys(CAP_ADD).sort()) {
    if (!(name in services)) continue; const writable = [...writableTargets(serviceOf(services, name))].sort(); const allowed = [...(WRITABLE_PATHS[name] ?? [])].sort();
    if (writable.join("|") !== allowed.join("|")) errors.push(name + "'s writable paths are " + (writable.join(", ") || "none") + ", but the container writes " + (allowed.join(", ") || "nowhere") + " — every path it writes must be a volume or a tmpfs, and every bind mount must be read-only");
  }
  for (const raw of listOf(serviceOf(services, "api").volumes)) {
    const volume = isRecord(raw) ? raw : {};
    if (volume.type === "bind" && volume.target !== "/run/cms-learn/host.env") errors.push("api mounts " + String(volume.source) + " at " + String(volume.target) + "; the image must carry what it renders");
  }
  return errors;
}
async function checkSecurity(configPath: string): Promise<void> {
  const cfg = (await jsonFile(configPath)) as J; const services = servicesOf(cfg); const errors: string[] = [...exposureErrors(services), ...networkErrors(cfg, services), ...writableErrors(services)];
  for (const name of Object.keys(services).sort()) if (!(name in CAP_ADD)) errors.push(name + " has no row in the hardening table — a service cannot join the stack unexplained");
  for (const name of Object.keys(CAP_ADD).sort()) {
    if (!(name in services)) errors.push("the hardening table names " + name + ", which no service defines"); else errors.push(...hardeningErrors(name, serviceOf(services, name)));
  }
  reportErrors(errors); console.log("  " + Object.keys(services).length + " services: exposure, isolation and hardening invariants hold");
}
async function checkBuilt(releasePath: string, composePath: string): Promise<void> {
  const release = Bun.TOML.parse(await textFile(releasePath)) as J; const services = servicesOf((await yamlFile(composePath)) as J);
  const images = isRecord(release.images) ? release.images : {}; const built = Object.fromEntries(Object.entries(images).filter(([, e]) => isRecord(e) && e.kind === "built")) as Record<string, J>;
  const tail = (value: unknown): string => String(value ?? "").replace(/\/+$/, "").split("/").at(-1) ?? ""; const errors: string[] = [];
  for (const [key, entry] of Object.entries(built).sort(([l], [r]) => l.localeCompare(r))) {
    const wanted = String(entry.ref) + ":" + BUILT_SUFFIX; const matching = Object.keys(services).filter((name) => serviceOf(services, name).image === wanted);
    if (matching.length === 0) { errors.push("built image " + key + " (" + wanted + ") is used by no service"); continue; }
    for (const name of matching) {
      const build = serviceOf(services, name).build;
      if (!isRecord(build) || !build.context) { errors.push("service " + name + " runs built image " + key + " without a build section — compose build would produce nothing"); continue; }
      if (tail(build.context) !== tail(entry.context)) errors.push("service " + name + " builds from " + String(build.context) + ", but release.toml builds " + key + " from " + String(entry.context)); if (entry.dockerfile !== undefined && entry.dockerfile !== null && build.dockerfile !== entry.dockerfile) errors.push("service " + name + " builds from " + String(build.dockerfile) + ", but release.toml names " + String(entry.dockerfile));
    }
  }
  const refs = new Set(Object.values(built).map((e) => String(e.ref) + ":" + BUILT_SUFFIX)); for (const name of Object.keys(services)) if (serviceOf(services, name).build !== undefined && serviceOf(services, name).build !== null && !refs.has(String(serviceOf(services, name).image))) errors.push("service " + name + " has a build section but release.toml does not call its image built");
  reportErrors(errors); console.log("  " + Object.keys(built).length + " built image(s) each have a matching build section");
}
async function checkEnvExample(src: string, dst: string): Promise<void> {
  const source = await textFile(src);
  const trailing = source.endsWith("\n") ? "\n" : "";
  const lines = (trailing ? source.slice(0, -1) : source).split(/\r?\n/);
  const out = lines.map((line) => {
    const match = /^([A-Z0-9_]+)=/.exec(line);
    const value = match ? ENV_VALUES[match[1]] : undefined;
    return match && value !== undefined ? match[1] + "=" + value : line;
  });
  await Bun.write(dst, out.join("\n") + trailing);
}
function mountTarget(crowdsec: J, fragment: string): string | null {
  for (const raw of listOf(crowdsec.volumes)) {
    const [source, target] = isRecord(raw) ? [String(raw.source ?? ""), String(raw.target ?? "")] : String(raw).split(":").slice(0, 2); if (source.includes(fragment)) return target;
  }
  return null;
}
async function checkAppsec(deploy: string): Promise<void> {
  const crowdsec = serviceOf(servicesOf((await yamlFile(join(deploy, "docker-compose.yml"))) as J), "crowdsec"); const errors: string[] = []; if (mountTarget(crowdsec, "crowdsec/appsec.yaml") !== "/etc/crowdsec/acquis.d/appsec.yaml") errors.push("the AppSec datasource is not mounted where CrowdSec reads acquisition files");
  if (!String(mountTarget(crowdsec, "crowdsec/appsec-config.yaml") ?? "").startsWith("/etc/crowdsec/appsec-configs/")) errors.push("the AppSec config is not mounted under /etc/crowdsec/appsec-configs"); if (mountTarget(crowdsec, "crowdsec/profiles.yaml") !== "/etc/crowdsec/profiles.yaml") errors.push("the WAF remediation profile is not mounted as CrowdSec's profiles file");
  const env = isRecord(crowdsec.environment) ? crowdsec.environment : {};
  if (!String(env.APPSEC_RULES ?? "").includes("crowdsecurity/crs")) errors.push("the CRS AppSec rules are not installed by the service"); const datasource = (await yamlFile(join(deploy, "crowdsec/appsec.yaml"))) as J; const listenPort = String(datasource.listen_addr ?? "").split(":").at(-1) ?? "";
  const found = /appsec_url\s+http:\/\/[^:]+:(\d+)/.exec(await textFile(join(deploy, "Caddyfile"))); if (found === null) errors.push("the Caddyfile declares no appsec_url");
  else if (found[1] !== listenPort) errors.push("the Caddyfile calls AppSec on port " + found[1] + ", but the datasource listens on " + listenPort); const config = (await yamlFile(join(deploy, "crowdsec/appsec-config.yaml"))) as J;
  if (config.name !== datasource.appsec_config) errors.push("the datasource loads " + String(datasource.appsec_config) + ", but the mounted config is named " + String(config.name)); if (!(await textFile(join(deploy, "crowdsec/profiles.yaml"))).includes('Alert.Kind == "waf"')) errors.push("no profile turns a waf alert into a decision");
  reportErrors(errors); console.log("  AppSec is mounted and the Caddyfile calls its listener on port " + listenPort);
}
async function checkPolicy(caddyPath: string, apiPath: string, templatesDir: string): Promise<void> {
  const edge = await textFile(caddyPath), api = await textFile(apiPath); const header = /Content-Security-Policy "([^"]+)"/.exec(edge); if (header === null) fail("the edge sets no Content-Security-Policy");
  const policy = header[1]; const required = ["default-src 'self'", "script-src 'self'", "frame-ancestors 'none'", "base-uri 'none'", "object-src 'none'", "report-uri /csp-report"]; const missing = required.filter((directive) => !policy.includes(directive));
  if (missing.length > 0) fail("the policy does not carry: " + missing.join(", ")); if (edge.includes("Content-Security-Policy-Report-Only")) fail("the edge reports violations without blocking them");
  if (!api.includes('"/csp-report"')) fail("the edge sends reports to /csp-report and no service registers that path"); const templates = readdirSync(templatesDir).filter((name) => name.endsWith(".html")).sort(); const inline: string[] = [];
  for (const name of templates) if (/<script(?![^>]*\bsrc=)[^>]*>/.test(await textFile(join(templatesDir, name)))) inline.push(name); if (inline.length > 0) fail("these templates carry an inline script the policy would block: " + inline.join(", "));
  console.log("  policy enforces, reports to a path the api serves, and " + templates.length + " template(s) carry no inline script");
}
function walkAdapted(node: unknown, paths: unknown[], handlers: Handler[]): void {
  if (Array.isArray(node)) { for (const item of node) walkAdapted(item, paths, handlers); return; }
  if (!isRecord(node)) return; let matched = paths;
  for (const matcher of listOf(node.match)) if (isRecord(matcher) && Array.isArray(matcher.path)) matched = matched.concat(matcher.path); if (node.handler === "reverse_proxy") handlers.push({ paths: matched, dials: listOf(node.upstreams).map((u) => (isRecord(u) ? u.dial : undefined)) });
  for (const value of Object.values(node)) walkAdapted(value, matched, handlers);
}
async function checkPanel(adaptedPath: string, examplePath: string, configPath: string): Promise<void> {
  const adapted = await jsonFile(adaptedPath); let panelPort: number | null = null;
  for (const raw of (await textFile(examplePath)).split(/\r?\n/)) {
    const match = /^CMSLEARN_PANEL_LISTEN_PORT=([0-9]+)$/.exec(raw.trim()); if (match) panelPort = Number(match[1]);
  }
  if (panelPort === null) fail("deploy gate FAILED: deploy/host.env.example names no CMSLEARN_PANEL_LISTEN_PORT"); const handlers: Handler[] = [];
  walkAdapted(adapted, [], handlers); const panel = handlers.filter((h) => h.paths.includes("/admin") || h.paths.includes("/admin/*")).flatMap((h) => h.dials); const publicDials = handlers.filter((h) => h.paths.length === 0).flatMap((h) => h.dials);
  const errors: string[] = []; if (panel.length === 0) errors.push("/admin is not routed to the panel listener: deploy/Caddyfile has no /admin handler");
  else if (panel.length !== 1 || panel[0] !== "api:" + panelPort) errors.push("/admin is not routed to the panel listener: it reaches " + panel.join(", ") + ", while deploy/host.env.example names CMSLEARN_PANEL_LISTEN_PORT=" + panelPort); if (publicDials.length === 0) errors.push("no catch-all route serves the site");
  else if (publicDials.includes("api:" + panelPort)) errors.push("the catch-all and /admin share api:" + panelPort + "; the panel needs a listener of its own"); const services = servicesOf((await jsonFile(configPath)) as J); const exposed = new Set(listOf(serviceOf(services, "api").expose).map((port) => Number(String(port).split("/")[0])));
  if (!exposed.has(panelPort)) errors.push("api does not expose " + panelPort + ", the panel port the host file names"); reportErrors(errors);
  console.log("  /admin reaches the panel listener on api:" + panelPort + "; the catch-all keeps the site on api:8080");
}
async function printPrometheusImage(configPath: string): Promise<void> {
  console.log(String(serviceOf(servicesOf((await jsonFile(configPath)) as J), "prometheus").image ?? ""));
}
async function checkObjectsCredential(configPath: string): Promise<void> {
  const env = envOf(servicesOf((await jsonFile(configPath)) as J), "objects"); for (const name of ["AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY"]) if (!env[name]) fail("deploy gate FAILED: objects does not take " + name + " from .env");
}
async function checkMounts(configPath: string, repo: string, deploy: string): Promise<void> {
  const services = servicesOf((await jsonFile(configPath)) as J); const schema = services.schema; if (!isRecord(schema)) fail("deploy gate FAILED: the stack has no schema service");
  const wanted: Record<string, string> = { "/app/deploy/plan": "deploy/plan", "/app/tools": "tools", "/app/docs/dependencies.md": "docs/dependencies.md" }; const mounted: Record<string, J> = {};
  for (const raw of listOf(schema.volumes)) if (isRecord(raw)) mounted[String(raw.target)] = raw; const sameTree = realpathSync(deploy) === realpathSync(join(repo, "deploy"));
  for (const [target, suffix] of Object.entries(wanted)) {
    const volume = mounted[target]; if (volume === undefined) fail("deploy gate FAILED: the schema service does not mount " + target + "; the migrate step cannot read what it runs");
    if (volume.read_only !== true) fail("deploy gate FAILED: the schema service mounts " + target + " writable"); const source = String(volume.source ?? "").replace(/\\/g, "/");
    if (!source.endsWith(suffix)) fail("deploy gate FAILED: the schema service mounts " + target + " from " + source); if (sameTree && !existsSync(source)) fail("deploy gate FAILED: the schema service mounts " + target + " from " + source + ", which does not exist");
  }
  console.log("  the migrate step mounts the plan, the tools and the pin it reads");
}
function roleOf(url: string, name: string, role: string): void {
  if (!url.includes(role)) fail("deploy gate FAILED: " + name + " does not connect as " + role + ": " + JSON.stringify(url)); if (url.split("@")[0].split("//").at(-1)?.includes(":")) fail("deploy gate FAILED: " + name + "'s database URL carries a password");
}
async function readRoles(configPath: string, examplePath: string): Promise<void> {
  const services = servicesOf((await jsonFile(configPath)) as J); const line = (await textFile(examplePath)).split(/\r?\n/).find((l) => l.startsWith("CMSLEARN_DATABASE_URL=")); if (line === undefined) fail("deploy gate FAILED: the host file names no database URL");
  roleOf(line.slice("CMSLEARN_DATABASE_URL=".length), "api", "cmslearn_api_user"); const judgeEnv = envOf(services, "judge");
  roleOf(String(judgeEnv.CMSLEARN_DATABASE_URL ?? ""), "judge", "cmslearn_judge_user");
  for (const name of Object.keys(services)) {
    const env = envOf(services, name); if ("PGPASSWORD" in env) fail("deploy gate FAILED: " + name + " carries a database password in the environment");
    for (const [key, value] of Object.entries(env)) if (typeof value === "string" && CREDENTIAL_URL.test(value)) fail("deploy gate FAILED: " + name + "'s " + key + " carries a password in a connection URL");
  }
  for (const [name, secretName] of Object.entries(CREDENTIAL_JOBS)) {
    const svc = serviceOf(services, name); const passfile = String(envOf(services, name).PGPASSFILE ?? ""); if (!passfile) fail("deploy gate FAILED: " + name + " does not name the file its password comes from");
    const entries = listOf(svc.secrets); if (entries.length === 0) fail("deploy gate FAILED: " + name + " mounts no secret");
    if (!isRecord(entries[0]) || entries[0].source !== secretName) fail("deploy gate FAILED: " + name + " does not mount " + secretName); const expected = "install -m 600 /run/secrets/" + secretName + " " + passfile;
    if (!listOf(svc.entrypoint).map(String).join(" ").includes(expected)) fail("deploy gate FAILED: " + name + " does not install its secret as " + passfile + " with mode 600; a 0444 secret is ignored by libpq");
  }
  console.log("  no service carries a password in an environment or a URL"); console.log("  every credential job reads a mounted file; the owner credential is the schema (DDL) and the backup (full dump)");
}
async function checkHealth(configPath: string, examplePath: string): Promise<void> {
  const services = servicesOf((await jsonFile(configPath)) as J); let db = "cmslearn"; for (const line of (await textFile(examplePath)).split(/\r?\n/)) if (line.startsWith("POSTGRES_DB=")) db = line.slice("POSTGRES_DB=".length).trim() || db;
  const healthcheck = serviceOf(services, "database").healthcheck; const test = listOf(isRecord(healthcheck) ? healthcheck.test : []).map(String).join(" "); if (test.includes("pg_isready")) fail("deploy gate FAILED: the database health check probes the server (pg_isready), not the application database " + db + "; a stack with no " + db + " database would report healthy");
  if (!test.includes("psql") || !test.includes(db)) fail("deploy gate FAILED: the database health check does not query " + db + " as the application role"); console.log("  the database health check queries the application database " + db);
}
async function checkBackupMounts(configPath: string): Promise<void> {
  const services = servicesOf((await jsonFile(configPath)) as J); const targets = new Set(listOf(serviceOf(services, "backup").volumes).filter(isRecord).map((v) => String(v.target))); for (const want of ["/run/cms-learn/secrets", "/run/cms-learn/roles.sql"]) if (!targets.has(want)) fail("deploy gate FAILED: the backup service does not mount " + want + "; the restore drill cannot recreate the roles a dump names");
  console.log("  the backup service carries the role material the drill needs");
}
type Command = (args: string[]) => Promise<void>;
const COMMANDS: Record<string, Command> = {
  security: (a) => checkSecurity(arg(a, 0, "config")),
  built: (a) => checkBuilt(arg(a, 0, "release"), arg(a, 1, "compose")),
  "env-example": (a) => checkEnvExample(arg(a, 0, "src"), arg(a, 1, "dst")),
  appsec: (a) => checkAppsec(arg(a, 0, "deploy")),
  policy: (a) => checkPolicy(arg(a, 0, "caddy"), arg(a, 1, "api"), arg(a, 2, "templates")),
  panel: (a) => checkPanel(arg(a, 0, "adapted"), arg(a, 1, "example"), arg(a, 2, "config")),
  "prometheus-image": (a) => printPrometheusImage(arg(a, 0, "config")),
  "objects-credential": (a) => checkObjectsCredential(arg(a, 0, "config")),
  mounts: (a) => checkMounts(arg(a, 0, "config"), arg(a, 1, "repo"), arg(a, 2, "deploy")),
  roles: (a) => readRoles(arg(a, 0, "config"), arg(a, 1, "example")),
  health: (a) => checkHealth(arg(a, 0, "config"), arg(a, 1, "example")),
  "backup-mounts": (a) => checkBackupMounts(arg(a, 0, "config")),
};
async function main(argv: readonly string[]): Promise<number> {
  const command = COMMANDS[argv[0] ?? ""];
  if (command === undefined) { console.error("usage: bun run tools/parse.ts <command> ..."); return 2; }
  try { await command(argv.slice(1)); } catch (error) { console.error(error instanceof Error ? error.message : String(error)); return 1; }
  return 0;
}
if (import.meta.main) process.exitCode = await main(process.argv.slice(2));
