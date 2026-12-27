import { readFileSync } from "node:fs";
import { join } from "node:path";

import {
  Checks,
  composeExec,
  envRequired,
  envValue,
  main,
  requireDocker,
  ROOT,
  runBunOnNetwork,
  serviceContainer,
} from "./lib.ts";

const GARAGE_CONFIG = "/etc/garage/garage.toml";

function garage(args: string[]) {
  return composeExec("garage", ["/garage", "-c", GARAGE_CONFIG, ...args]);
}

function garageOutput(args: string[]): string {
  const result = garage(args);
  return `${result.stdout}${result.stderr}`;
}

function waitGarageReady(): void {
  for (let attempt = 0; attempt < 40; attempt += 1) {
    if (garage(["status"]).exitCode === 0) {
      return;
    }
    Bun.sleepSync(250);
  }
  throw new Error(`garage did not become ready: ${garageOutput(["status"]).trim().slice(0, 300)}`);
}

function ensureLayout(): string {
  const show = garageOutput(["layout", "show"]);
  const match = /cluster layout version:\s*(\d+)/i.exec(show);
  if (match === null) {
    throw new Error(`cannot read the garage layout version from: ${show.trim().slice(0, 200)}`);
  }
  let version = Number.parseInt(match[1] ?? "0", 10);
  if (version > 0) {
    return `layout version ${version}`;
  }
  const nodeOutput = garageOutput(["node", "id"]);
  const node = /^([0-9a-f]{64})@/m.exec(nodeOutput)?.[1];
  if (node === undefined) {
    throw new Error(`garage node id not found: ${nodeOutput.trim().slice(0, 200)}`);
  }
  const assigned = garage(["layout", "assign", "-z", "dc1", "-c", "1G", node]);
  if (assigned.exitCode !== 0) {
    throw new Error(`garage layout assign failed: ${(assigned.stderr || assigned.stdout).trim()}`);
  }
  const applied = garage(["layout", "apply", "--version", "1"]);
  if (applied.exitCode !== 0) {
    throw new Error(`garage layout apply failed: ${(applied.stderr || applied.stdout).trim()}`);
  }
  const after = /cluster layout version:\s*(\d+)/i.exec(garageOutput(["layout", "show"]));
  version = Number.parseInt(after?.[1] ?? "0", 10);
  if (version < 1) {
    throw new Error("garage layout apply did not advance the cluster layout version");
  }
  return `layout assigned to node ${node.slice(0, 8)}..., version ${version}`;
}

function ensureBucket(checks: Checks, bucket: string): void {
  const info = garage(["bucket", "info", bucket]);
  let action = "exists";
  if (info.exitCode !== 0) {
    const created = garage(["bucket", "create", bucket]);
    if (created.exitCode !== 0) {
      throw new Error(`garage bucket create ${bucket} failed: ${(created.stderr || created.stdout).trim()}`);
    }
    action = "created";
  }
  checks.ok(`garage bucket ${bucket}`, action);
}

function ensureKeyAccess(checks: Checks, bucket: string, keyId: string): void {
  const key = garage(["key", "info", keyId]);
  if (key.exitCode !== 0) {
    throw new Error(
      `garage key ${keyId} from deploy/.env is missing; create it and set GARAGE_ACCESS_KEY_ID/GARAGE_SECRET_ACCESS_KEY`,
    );
  }
  const allowed = garage(["bucket", "allow", "--read", "--write", "--owner", bucket, "--key", keyId]);
  if (allowed.exitCode !== 0) {
    throw new Error(
      `garage bucket allow ${bucket} --key ${keyId} failed: ${(allowed.stderr || allowed.stdout).trim()}`,
    );
  }
  checks.ok(`garage key ${keyId} read/write on ${bucket}`, "bucket allow --read --write --owner");
}

function ensureBouncer(checks: Checks): void {
  const listed = composeExec("crowdsec", ["cscli", "bouncers", "list", "-o", "json"]);
  if (listed.exitCode === 0) {
    const text = listed.stdout.trim();
    if (text.includes("caddy-proxy")) {
      checks.ok("crowdsec bouncer caddy-proxy", "present in cscli bouncers list");
      return;
    }
  }
  const added = composeExec("crowdsec", ["cscli", "bouncers", "add", "caddy-proxy", "-o", "raw"]);
  if (added.exitCode !== 0) {
    throw new Error(`cscli bouncers add caddy-proxy failed: ${(added.stderr || added.stdout).trim()}`);
  }
  checks.ok(
    "crowdsec bouncer caddy-proxy",
    "created now; set CROWDSEC_API_KEY in deploy/.env and restart proxy if sign-in fails",
  );
}

function ensureStreams(checks: Checks): void {
  const streamsPath = join(ROOT, "deploy/nats/streams.json");
  const document = JSON.parse(readFileSync(streamsPath, "utf8")) as {
    streams: { name: string }[];
  };
  const natsUrl = process.env.CMS_PROOF_NATS_URL ?? "nats://nats:4222";
  const result = runBunOnNetwork(
    [
      "/stack/tools/bench/stack/net.ts",
      "nats-create",
      "--streams",
      "/stack/deploy/nats/streams.json",
      "--url",
      natsUrl,
    ],
    { timeoutMs: 60000 },
  );
  const lines = result.stdout
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line !== "");
  if (result.exitCode !== 0) {
    throw new Error(
      `NATS stream provisioning failed: ${(result.stderr || result.stdout).trim().slice(0, 400)}`,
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
  serviceContainer("garage");
  waitGarageReady();
  checks.ok("garage readiness", "garage status answered");
  checks.ok("garage layout", ensureLayout());
  const buckets = [...new Set([envValue("GARAGE_BUCKET", "cms-learn"), "submissions"])];
  const keyId = envRequired("GARAGE_ACCESS_KEY_ID");
  for (const bucket of buckets) {
    ensureBucket(checks, bucket);
  }
  for (const bucket of buckets) {
    ensureKeyAccess(checks, bucket, keyId);
  }
  ensureBouncer(checks);
  ensureStreams(checks);
  return checks.finish("stack provision");
}

if (import.meta.main) {
  await main(run);
}
