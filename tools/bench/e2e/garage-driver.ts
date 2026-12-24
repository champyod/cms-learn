import { createHash, createHmac, randomBytes } from "node:crypto";
import { readFileSync } from "node:fs";
import { join } from "node:path";

interface Manifest {
  garage: { s3_api_port: number; bucket: string };
}

interface Options {
  root: string;
  port: number;
  accessKey: string;
  secretKey: string;
}

const EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

function option(argv: readonly string[], flag: string): string {
  const index = argv.indexOf(flag);
  if (index < 0 || argv[index + 1] === undefined) throw new Error(`missing ${flag}`);
  return argv[index + 1] ?? "";
}

function sha256Hex(data: string | Uint8Array): string {
  return createHash("sha256").update(data).digest("hex");
}

function hmac(key: Buffer | string, data: string): Buffer {
  return createHmac("sha256", key).update(data).digest();
}

function encodePath(path: string): string {
  return path.split("/").map((segment) => encodeURIComponent(segment).replace(/[!'()*]/g, (ch) => `%${ch.charCodeAt(0).toString(16).toUpperCase()}`)).join("/");
}

function regionOf(root: string): string {
  const text = readFileSync(join(root, "deploy/garage/garage.toml"), "utf8");
  const match = /^\s*s3_region\s*=\s*"([^"]+)"/m.exec(text);
  return match?.[1] ?? "us-east-1";
}

function signedHeaders(method: string, host: string, path: string, body: Uint8Array, accessKey: string, secretKey: string, region: string): Record<string, string> {
  const now = new Date();
  const amzDate = `${now.toISOString().replace(/[-:]/g, "").replace(/\.\d{3}Z$/, "Z")}`;
  const dateStamp = amzDate.slice(0, 8);
  const payloadHash = method === "GET" ? EMPTY_SHA256 : sha256Hex(body);
  const canonicalHeaders = `host:${host}\nx-amz-content-sha256:${payloadHash}\nx-amz-date:${amzDate}\n`;
  const signed = "host;x-amz-content-sha256;x-amz-date";
  const canonicalRequest = `${method}\n${encodePath(path)}\n\n${canonicalHeaders}\n${signed}\n${payloadHash}`;
  const scope = `${dateStamp}/${region}/s3/aws4_request`;
  const stringToSign = `AWS4-HMAC-SHA256\n${amzDate}\n${scope}\n${sha256Hex(canonicalRequest)}`;
  const signingKey = hmac(hmac(hmac(hmac(`AWS4${secretKey}`, dateStamp), region), "s3"), "aws4_request");
  const signature = createHmac("sha256", signingKey).update(stringToSign).digest("hex");
  return {
    Host: host,
    "x-amz-content-sha256": payloadHash,
    "x-amz-date": amzDate,
    Authorization: `AWS4-HMAC-SHA256 Credential=${accessKey}/${scope}, SignedHeaders=${signed}, Signature=${signature}`,
  };
}

async function main(argv: readonly string[]): Promise<number> {
  const root = option(argv, "--root");
  const options: Options = {
    root,
    port: Number.parseInt(option(argv, "--port"), 10),
    accessKey: option(argv, "--access-key"),
    secretKey: option(argv, "--secret-key"),
  };
  const manifest = JSON.parse(readFileSync(join(root, "tools/bench/e2e/manifest.json"), "utf8")) as Manifest;
  const region = regionOf(root);
  const host = `127.0.0.1:${options.port}`;
  const base = `http://${host}`;
  const bucket = manifest.garage.bucket;
  const key = "e2e/sha256-probe.bin";
  const path = `/${bucket}/${key}`;
  const body = randomBytes(64 * 1024);
  const expected = sha256Hex(body);
  const failures: string[] = [];
  const checks: string[] = [];

  const putHeaders = signedHeaders("PUT", host, path, body, options.accessKey, options.secretKey, region);
  const put = await fetch(`${base}${path}`, { method: "PUT", headers: putHeaders, body });
  if (put.status !== 200) failures.push(`PUT ${path} returned HTTP ${put.status}: ${(await put.text()).slice(0, 120)}`);
  else checks.push(`PUT ${bucket}/${key} (${body.length} bytes) -> 200`);

  const getHeaders = signedHeaders("GET", host, path, new Uint8Array(), options.accessKey, options.secretKey, region);
  const get = await fetch(`${base}${path}`, { method: "GET", headers: getHeaders });
  const received = new Uint8Array(await get.arrayBuffer());
  if (get.status !== 200) failures.push(`GET ${path} returned HTTP ${get.status}`);
  else if (sha256Hex(received) !== expected) failures.push(`GET ${path} returned sha256 ${sha256Hex(received)}, expected ${expected}`);
  else checks.push(`GET ${bucket}/${key} sha256 matches ${expected.slice(0, 16)}...`);

  const anonymous = await fetch(`${base}${path}`, { method: "GET" });
  if (anonymous.status === 200) failures.push("an unsigned GET returned 200; the bucket is world-readable");
  else checks.push(`unsigned GET refused with HTTP ${anonymous.status}`);

  for (const check of checks) console.log(`  [ok]   garage ${check}`);
  for (const failure of failures) console.log(`  [!!]   garage ${failure}`);
  return failures.length === 0 ? 0 : 1;
}

if (import.meta.main) {
  main(process.argv.slice(2)).then((code) => process.exit(code)).catch((error: unknown) => {
    console.error(`garage driver FAILED: ${error instanceof Error ? error.message : String(error)}`);
    process.exit(1);
  });
}
