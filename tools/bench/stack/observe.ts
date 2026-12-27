import { readFileSync } from "node:fs";
import { join } from "node:path";

import {
  Checks,
  compose,
  envValue,
  main,
  PreconditionError,
  requireDocker,
  ROOT,
  run,
} from "./lib.ts";

const APP_SERVICES = [
  "gateway",
  "auth",
  "control",
  "bank",
  "classroom",
  "submission",
  "judge-broker",
  "judge-runner",
  "generator",
];

const SUPPORT_SERVICES = [
  "proxy",
  "crowdsec",
  "step-ca",
  "step-ca-issuer",
  "garage",
  "garage-tls",
  "valkey",
  "nats",
  "database",
  "backup",
  "llm-egress-proxy",
];

const ONE_SHOT_SERVICES = new Set(["signoz-schema-migrator", "signoz-retention"]);

interface ComposePsRow {
  Service?: string;
  Name?: string;
  State?: string;
  Health?: string;
  Status?: string;
  ExitCode?: number;
}

interface ObservabilityContract {
  allowed_profiles: string[];
  profiles: Record<string, { services: string[] }>;
}

interface GuardCase {
  profiles: string;
  envName: string;
  exitCode: number;
  message: string;
}

const GUARD_CASES: GuardCase[] = [
  { profiles: "obs-lean", envName: "production", exitCode: 0, message: "observability profile enabled" },
  { profiles: "obs-apm", envName: "production", exitCode: 0, message: "observability profile enabled" },
  {
    profiles: "obs-lean,obs-apm",
    envName: "production",
    exitCode: 1,
    message: "obs-guard: both obs-lean and obs-apm are enabled; choose exactly one",
  },
  {
    profiles: "obs-unknown",
    envName: "production",
    exitCode: 1,
    message: "obs-guard: unknown COMPOSE_PROFILES entry 'obs-unknown'; allowed profiles are obs-lean and obs-apm",
  },
  {
    profiles: "",
    envName: "production",
    exitCode: 1,
    message: "obs-guard: COMPOSE_PROFILES is empty in production; set obs-lean or obs-apm",
  },
  {
    profiles: "",
    envName: "development",
    exitCode: 0,
    message: "no observability profile selected outside production",
  },
  {
    profiles: "bootstrap",
    envName: "production",
    exitCode: 1,
    message: "obs-guard: COMPOSE_PROFILES is empty in production; set obs-lean or obs-apm",
  },
  {
    profiles: "bootstrap",
    envName: "development",
    exitCode: 0,
    message: "no observability profile selected outside production",
  },
  {
    profiles: "obs-lean,bootstrap",
    envName: "production",
    exitCode: 0,
    message: "observability profile enabled",
  },
];

function parsePs(text: string): ComposePsRow[] {
  const trimmed = text.trim();
  if (trimmed === "") {
    return [];
  }
  if (trimmed.startsWith("[")) {
    return JSON.parse(trimmed) as ComposePsRow[];
  }
  if (trimmed.startsWith("{")) {
    try {
      return [JSON.parse(trimmed) as ComposePsRow];
    } catch {
      return trimmed.split(/\r?\n/).map((line) => JSON.parse(line) as ComposePsRow);
    }
  }
  const rows: ComposePsRow[] = [];
  for (const line of trimmed.split(/\r?\n/)) {
    const item = line.trim();
    if (item !== "") {
      rows.push(JSON.parse(item) as ComposePsRow);
    }
  }
  return rows;
}

function healthOf(row: ComposePsRow | undefined): string {
  if (row === undefined) {
    return "";
  }
  if (row.Health !== undefined && row.Health !== "") {
    return row.Health;
  }
  const match = /\((healthy|unhealthy|starting)\)/.exec(row.Status ?? "");
  return match?.[1] ?? "";
}

function exitCodeOf(row: ComposePsRow | undefined): number | null {
  if (row === undefined) {
    return null;
  }
  if (typeof row.ExitCode === "number") {
    return row.ExitCode;
  }
  const match = /\((-?\d+)\)/.exec(row.Status ?? "");
  return match === null ? null : Number.parseInt(match[1] ?? "", 10);
}

function stateOf(row: ComposePsRow | undefined): string {
  return (row?.State ?? "").toLowerCase();
}

function guardMatrix(checks: Checks): void {
  const mismatches: string[] = [];
  for (const item of GUARD_CASES) {
    const result = run("sh", [join(ROOT, "deploy/obs-guard.sh")], {
      env: { COMPOSE_PROFILES: item.profiles, DEPLOYMENT_ENV: item.envName },
    });
    const output = `${result.stdout}${result.stderr}`;
    if (result.exitCode !== item.exitCode || !output.includes(item.message)) {
      mismatches.push(
        `${item.profiles || "empty"}/${item.envName}: exit ${result.exitCode}, output ${output.trim().slice(0, 120)}`,
      );
    }
  }
  checks.record(
    "obs-guard profile matrix",
    mismatches.length === 0,
    mismatches.length === 0
      ? `${GUARD_CASES.length}/${GUARD_CASES.length} profile cases accepted/refused with the contract message`
      : mismatches.join("; "),
  );
}

function statusChecks(checks: Checks, rows: ComposePsRow[], profile: string, contract: ObservabilityContract): void {
  const byService = new Map<string, ComposePsRow>();
  for (const row of rows) {
    const service = row.Service ?? "";
    if (service !== "") {
      byService.set(service, row);
    }
  }
  const appOk = APP_SERVICES.every((service) => {
    const row = byService.get(service);
    return stateOf(row) === "running" && healthOf(row) === "healthy";
  });
  checks.record(
    "9 application containers healthy (8 services)",
    appOk,
    APP_SERVICES.map((service) => {
      const row = byService.get(service);
      return `${service}=${stateOf(row) || "missing"}/${healthOf(row) || "-"}`;
    }).join(" "),
  );
  const supportOk = SUPPORT_SERVICES.every((service) => {
    const row = byService.get(service);
    return stateOf(row) === "running" && healthOf(row) === "healthy";
  });
  checks.record(
    "support services healthy",
    supportOk,
    SUPPORT_SERVICES.map((service) => {
      const row = byService.get(service);
      return `${service}=${stateOf(row) || "missing"}/${healthOf(row) || "-"}`;
    }).join(" "),
  );
  const profileServices = contract.profiles[profile]?.services ?? [];
  const profileReport: string[] = [];
  let profileOk = profileServices.length > 0;
  for (const service of profileServices) {
    const row = byService.get(service);
    if (ONE_SHOT_SERVICES.has(service)) {
      const ok = stateOf(row) === "exited" && exitCodeOf(row) === 0;
      profileOk = profileOk && ok;
      profileReport.push(`${service}=${stateOf(row) || "missing"}/${exitCodeOf(row)}`);
    } else {
      const ok = stateOf(row) === "running" && healthOf(row) === "healthy";
      profileOk = profileOk && ok;
      profileReport.push(`${service}=${stateOf(row) || "missing"}/${healthOf(row) || "-"}`);
    }
  }
  checks.record(
    `${profile} observability services`,
    profileOk,
    profileReport.join(" "),
  );
  const guard = byService.get("obs-guard");
  checks.record(
    "obs-guard completed successfully",
    stateOf(guard) === "exited" && exitCodeOf(guard) === 0,
    `obs-guard=${stateOf(guard) || "missing"}/${exitCodeOf(guard)}`,
  );
  const pkiInit = byService.get("pki-init");
  checks.record(
    "pki-init completed successfully",
    stateOf(pkiInit) === "exited" && exitCodeOf(pkiInit) === 0,
    `pki-init=${stateOf(pkiInit) || "missing"}/${exitCodeOf(pkiInit)}`,
  );
  const stackInit = byService.get("stack-init");
  checks.record(
    "stack-init completed successfully",
    stateOf(stackInit) === "exited" && exitCodeOf(stackInit) === 0,
    `stack-init=${stateOf(stackInit) || "missing"}/${exitCodeOf(stackInit)}`,
  );
  const otherProfiles = Object.keys(contract.profiles).filter((name) => name !== profile);
  const otherServices = otherProfiles.flatMap((name) => contract.profiles[name]?.services ?? []);
  const runningOther = otherServices.filter((service) => {
    if (profileServices.includes(service)) {
      return false;
    }
    return stateOf(byService.get(service)) === "running";
  });
  checks.record(
    "other profile is stopped",
    runningOther.length === 0,
    runningOther.length === 0
      ? "no service of the other profile is running"
      : `running: ${runningOther.join(", ")}`,
  );
}

async function runObserve(argv: readonly string[]): Promise<number> {
  requireDocker();
  const contract = JSON.parse(
    readFileSync(join(ROOT, "deploy/observability.json"), "utf8"),
  ) as ObservabilityContract;
  const flagIndex = argv.indexOf("--profile");
  const flagProfile = flagIndex >= 0 ? (argv[flagIndex + 1] ?? "") : "";
  if (flagProfile !== "" && !contract.allowed_profiles.includes(flagProfile)) {
    throw new PreconditionError(
      `--profile must be one of ${contract.allowed_profiles.join(", ")} (got ${flagProfile})`,
    );
  }
  const envProfile = envValue("COMPOSE_PROFILES", "");
  const profile = flagProfile !== "" ? flagProfile : envProfile;
  const checks = new Checks();
  checks.record(
    "selected observability profile",
    contract.allowed_profiles.includes(profile) &&
      (contract.allowed_profiles.includes(envProfile) || flagProfile !== ""),
    `deploy/.env COMPOSE_PROFILES=${envProfile || "empty"}${flagProfile === "" ? "" : `, --profile ${flagProfile}`}`,
  );
  guardMatrix(checks);
  const ps = compose(["ps", "-a", "--format", "json"]);
  if (ps.exitCode !== 0) {
    throw new Error(`docker compose ps failed: ${(ps.stderr || ps.stdout).trim().slice(0, 300)}`);
  }
  statusChecks(checks, parsePs(ps.stdout), profile, contract);
  return checks.finish("stack observe");
}

if (import.meta.main) {
  await main(() => runObserve(process.argv.slice(2)));
}
