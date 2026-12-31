import { readFileSync } from "node:fs";
import { join } from "node:path";

import {
  Checks,
  composeExec,
  composeVolume,
  envRequired,
  envValue,
  main,
  PreconditionError,
  requireDocker,
  ROOT,
  runBunOnNetwork,
  serviceExitCode,
  serviceContainer,
} from "./lib.ts";

const GARAGE_CONFIG = "/etc/garage/garage.toml";
const S3_KEY_NAMES = ["walg-writer", "bank-rw", "submission-rw", "judge-ro", "generator-rw"];

function garage(args: string[]) {
  return composeExec("garage", ["/garage", "-c", GARAGE_CONFIG, ...args]);
}

function garageOutput(args: string[]): string {
  const result = garage(args);
  return `${result.stdout}${result.stderr}`;
}

function oneShotCheck(checks: Checks, service: string): void {
  let code: number | null = null;
  try {
    serviceContainer(service);
    code = serviceExitCode(service);
  } catch (error) {
    if (!(error instanceof PreconditionError)) {
      throw error;
    }
  }
  checks.record(`${service} completed`, code === 0, `${service} exit ${String(code)}`);
}

function checkGarage(checks: Checks): void {
  const status = garage(["status"]);
  checks.record(
    "garage readiness",
    status.exitCode === 0,
    status.exitCode === 0 ? "garage status answered" : garageOutput(["status"]).trim().slice(0, 200),
  );
  const buckets = [...new Set([envValue("GARAGE_BUCKET", "cms-learn"), "submissions", "wal-g"])];
  for (const bucket of buckets) {
    const info = garage(["bucket", "info", bucket]);
    checks.record(
      `garage bucket ${bucket}`,
      info.exitCode === 0,
      info.exitCode === 0 ? "present" : garageOutput(["bucket", "info", bucket]).trim().slice(0, 200),
    );
  }
  const keyDir = join(ROOT, "deploy/secrets/s3_keys");
  for (const name of S3_KEY_NAMES) {
    const keyId = readFileSync(join(keyDir, `${name}.access_key_id`), "utf8").trim();
    const info = garage(["key", "info", keyId]);
    checks.record(
      `garage key ${name}`,
      info.exitCode === 0,
      info.exitCode === 0 ? keyId : garageOutput(["key", "info", keyId]).trim().slice(0, 200),
    );
  }
}

function ensureBouncer(checks: Checks): void {
  const listed = composeExec("crowdsec", ["cscli", "bouncers", "list", "-o", "json"]);
  if (listed.exitCode === 0 && listed.stdout.includes("caddy-bouncer")) {
    checks.ok("crowdsec bouncer caddy-bouncer", "present in cscli bouncers list");
    return;
  }
  const added = composeExec("crowdsec", [
    "cscli",
    "bouncers",
    "add",
    "caddy-bouncer",
    "--key",
    envRequired("CROWDSEC_API_KEY"),
    "-o",
    "raw",
  ]);
  if (added.exitCode !== 0) {
    throw new Error(`cscli bouncers add caddy-bouncer failed: ${(added.stderr || added.stdout).trim()}`);
  }
  checks.ok("crowdsec bouncer caddy-bouncer", "created with CROWDSEC_API_KEY from deploy/.env");
}

function ensureStreams(checks: Checks): void {
  const streamsPath = join(ROOT, "deploy/nats/streams.json");
  const document = JSON.parse(readFileSync(streamsPath, "utf8")) as {
    streams: { name: string }[];
  };
  const natsUrl = process.env.CMS_PROOF_NATS_URL ?? "tls://nats:4222";
  const result = runBunOnNetwork(
    [
      "/stack/tools/bench/stack/net.ts",
      "nats-create",
      "--streams",
      "/stack/deploy/nats/streams.json",
      "--url",
      natsUrl,
      "--ca-file",
      "/certs/current/ca.crt",
      "--cert-file",
      "/certs/current/tls.crt",
      "--key-file",
      "/certs/current/tls.key",
    ],
    {
      groups: ["10001"],
      mounts: [{ source: composeVolume("step-ca-cert-stack-init"), target: "/certs", readOnly: true }],
      timeoutMs: 60000,
    },
  );
  const lines = result.stdout
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line !== "");
  if (result.exitCode !== 0) {
    throw new Error(
      `NATS stream verification failed: ${(result.stderr || result.stdout).trim().slice(0, 400)}`,
    );
  }
  for (const line of lines) {
    console.log(`    ${line}`);
  }
  const verified = document.streams.filter((stream) =>
    lines.some((line) => line.startsWith(`nats stream ${stream.name}: `)),
  ).length;
  checks.record(
    "NATS JetStream streams",
    verified === document.streams.length,
    `${verified}/${document.streams.length} streams from deploy/nats/streams.json verified via JetStream API`,
  );
}

async function run(): Promise<number> {
  requireDocker();
  const checks = new Checks();
  oneShotCheck(checks, "pki-init");
  oneShotCheck(checks, "crowdsec-init");
  oneShotCheck(checks, "stack-init-garage");
  oneShotCheck(checks, "stack-init-nats");
  checkGarage(checks);
  ensureBouncer(checks);
  ensureStreams(checks);
  return checks.finish("stack provision");
}

if (import.meta.main) {
  await main(run);
}
