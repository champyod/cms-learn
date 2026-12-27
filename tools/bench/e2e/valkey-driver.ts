import { readFileSync } from "node:fs";
import { join } from "node:path";
import { connect as connectTls, type TLSSocket } from "node:tls";

interface Manifest {
  valkey: { maxmemory_policy: string; namespaces: Record<string, number> };
}

interface TlsMaterial {
  ca: Buffer;
  cert: Buffer;
  key: Buffer;
}

const RESP_TYPES = new Set(["+", "-", ":", "$", "*"]);
const ARRAY_END = "*";

function encode(args: readonly string[]): string {
  const parts = args.map((arg) => `$${Buffer.byteLength(arg)}\r\n${arg}\r\n`);
  return `*${args.length}\r\n${parts.join("")}`;
}

function parseAt(buffer: Buffer, offset: number): { value: unknown; next: number } | null {
  if (offset >= buffer.length) return null;
  const marker = String.fromCharCode(buffer[offset] ?? 0);
  if (!RESP_TYPES.has(marker)) throw new Error(`unexpected RESP marker ${JSON.stringify(marker)}`);
  const lineEnd = buffer.indexOf("\r\n", offset + 1);
  if (lineEnd < 0) return null;
  const line = buffer.subarray(offset + 1, lineEnd).toString("utf8");
  if (marker === "+" || marker === "-" || marker === ":") {
    const value = marker === ":" ? Number.parseInt(line, 10) : line;
    if (marker === "-") throw new Error(`valkey error: ${line}`);
    return { value, next: lineEnd + 2 };
  }
  if (marker === "$") {
    const length = Number.parseInt(line, 10);
    if (length < 0) return { value: null, next: lineEnd + 2 };
    const start = lineEnd + 2;
    if (buffer.length < start + length + 2) return null;
    return { value: buffer.subarray(start, start + length).toString("utf8"), next: start + length + 2 };
  }
  const count = Number.parseInt(line, 10);
  const items: unknown[] = [];
  let cursor = lineEnd + 2;
  for (let index = 0; index < count; index += 1) {
    const parsed = parseAt(buffer, cursor);
    if (parsed === null) return null;
    items.push(parsed.value);
    cursor = parsed.next;
  }
  return { value: items, next: cursor };
}

class RespClient {
  private buffer = Buffer.alloc(0);
  private pending: ((value: unknown) => void)[] = [];
  private stream: TLSSocket;

  constructor(port: number, host: string, tls: TlsMaterial) {
    this.stream = connectTls({ host, port, ca: tls.ca, cert: tls.cert, key: tls.key, servername: "localhost" });
    this.stream.on("data", (chunk) => this.onData(chunk));
    this.stream.on("error", () => undefined);
  }

  ready(): Promise<void> {
    return new Promise((resolve, reject) => {
      this.stream.once("error", reject);
      this.stream.once("secureConnect", () => resolve());
    });
  }

  private onData(chunk: Buffer): void {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    for (;;) {
      let parsed: { value: unknown; next: number } | null;
      try {
        parsed = parseAt(this.buffer, 0);
      } catch (error) {
        const reject = this.pending.shift();
        if (reject !== undefined) (reject as unknown as (reason: unknown) => void)(error);
        return;
      }
      if (parsed === null) return;
      this.buffer = this.buffer.subarray(parsed.next);
      const resolve = this.pending.shift();
      if (resolve !== undefined) resolve(parsed.value);
    }
  }

  command(args: readonly string[]): Promise<unknown> {
    return new Promise((resolve) => {
      this.pending.push(resolve);
      this.stream.write(encode(args));
    });
  }

  close(): void {
    this.stream.destroy();
  }
}

async function connectWithRetry(port: number, tls: TlsMaterial): Promise<RespClient> {
  let lastError: unknown = null;
  for (let attempt = 0; attempt < 40; attempt += 1) {
    const client = new RespClient(port, "127.0.0.1", tls);
    try {
      await client.ready();
      return client;
    } catch (error) {
      lastError = error;
      client.close();
      await Bun.sleep(250);
    }
  }
  throw new Error(`valkey did not accept connections on 127.0.0.1:${port}: ${String(lastError)}`);
}

function option(argv: readonly string[], flag: string): string {
  const index = argv.indexOf(flag);
  if (index < 0 || argv[index + 1] === undefined) throw new Error(`missing ${flag}`);
  return argv[index + 1] ?? "";
}

async function main(argv: readonly string[]): Promise<number> {
  const root = option(argv, "--root");
  const port = Number.parseInt(option(argv, "--port"), 10);
  const password = option(argv, "--password");
  const tls: TlsMaterial = {
    ca: readFileSync(option(argv, "--tls-ca")),
    cert: readFileSync(option(argv, "--tls-cert")),
    key: readFileSync(option(argv, "--tls-key")),
  };
  const manifest = JSON.parse(readFileSync(join(root, "tools/bench/e2e/manifest.json"), "utf8")) as Manifest;
  const failures: string[] = [];
  const checks: string[] = [];
  const client = await connectWithRetry(port, tls);
  try {
    const auth = await client.command(["AUTH", password]);
    if (auth !== "OK") failures.push(`AUTH returned ${String(auth)}, expected OK`);
    else checks.push("ACL AUTH over TLS with client certificate -> OK");
    const pong = await client.command(["PING"]);
    if (pong !== "PONG") failures.push(`PING returned ${String(pong)}, expected PONG`);
    else checks.push("PING -> PONG");
    const policy = await client.command(["CONFIG", "GET", "maxmemory-policy"]);
    const actualPolicy = Array.isArray(policy) ? String(policy[1]) : String(policy);
    if (actualPolicy !== manifest.valkey.maxmemory_policy) {
      failures.push(`maxmemory-policy is ${actualPolicy}, manifest requires ${manifest.valkey.maxmemory_policy}`);
    } else {
      checks.push(`maxmemory-policy ${actualPolicy}`);
    }
    for (const [namespace, ttl] of Object.entries(manifest.valkey.namespaces)) {
      const key = `${namespace}:e2e-probe`;
      const value = `probe-${namespace}`;
      const set = await client.command(["SET", key, value, "EX", String(ttl)]);
      const got = await client.command(["GET", key]);
      const ttlLeft = Number(await client.command(["TTL", key]));
      await client.command(["DEL", key]);
      if (set !== "OK" || got !== value) failures.push(`namespace ${namespace} round-trip failed`);
      else if (!(ttlLeft > 0 && ttlLeft <= ttl)) failures.push(`namespace ${namespace} TTL is ${ttlLeft}, expected 1..${ttl}`);
      else checks.push(`${namespace} EX ${ttl} TTL ${ttlLeft}`);
    }
  } finally {
    client.close();
  }
  for (const check of checks) console.log(`  [ok]   valkey ${check}`);
  for (const failure of failures) console.log(`  [!!]   valkey ${failure}`);
  return failures.length === 0 ? 0 : 1;
}

if (import.meta.main) {
  main(process.argv.slice(2)).then((code) => process.exit(code)).catch((error: unknown) => {
    console.error(`valkey driver FAILED: ${error instanceof Error ? error.message : String(error)}`);
    process.exit(1);
  });
}
