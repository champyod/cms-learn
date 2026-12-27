import { readFileSync } from "node:fs";
import { connect as connectNet, type Socket } from "node:net";
import { join } from "node:path";
import { connect as connectTls, type TLSSocket } from "node:tls";

interface StreamSpec {
  name: string;
  subjects: string[];
  retention: string;
  storage: string;
  num_replicas: number;
  max_msgs: number;
  max_bytes: number;
  max_age_ns: number;
  duplicate_window_ns?: number;
  discard: string;
  allow_rollup_hdrs: boolean;
  allow_direct: boolean;
}

interface StreamsDocument {
  streams: StreamSpec[];
}

interface Header {
  subject: string;
  reply: string;
  sid: string;
  headers: string;
  payload: Buffer;
}

interface TlsMaterial {
  ca: Buffer;
  cert: Buffer;
  key: Buffer;
}

interface ServerInfo {
  tls_required?: boolean;
}

type Waiter = (message: Header) => void;

class NatsClient {
  private buffer = Buffer.alloc(0);
  private sid = 0;
  private waiters: { sid: string; resolve: Waiter }[] = [];
  private stream!: TLSSocket;
  private credentials: { user: string; password: string };
  private port: number;
  private tls: TlsMaterial;
  private info: ServerInfo | null = null;

  constructor(port: number, credentials: { user: string; password: string }, tls: TlsMaterial) {
    this.port = port;
    this.credentials = credentials;
    this.tls = tls;
  }

  async open(): Promise<void> {
    const plain = await this.readPlainInfo();
    const info = this.info;
    if (info === null) throw new Error("NATS server sent no INFO line");
    if (info.tls_required !== true) throw new Error(`NATS server INFO reports tls_required=${String(info.tls_required)}, expected true for TLS on 4222`);
    this.stream = connectTls({ socket: plain, ca: this.tls.ca, cert: this.tls.cert, key: this.tls.key, servername: "localhost" });
    await new Promise<void>((resolve, reject) => {
      this.stream.once("error", reject);
      this.stream.once("secureConnect", () => resolve());
    });
    this.stream.on("data", (chunk: Buffer) => this.onData(chunk));
    this.stream.on("error", () => undefined);
    const connectOptions = { verbose: false, pedantic: false, tls_required: true, protocol: 1, version: "1.0.0", lang: "cms-e2e", headers: true, user: this.credentials.user, pass: this.credentials.password };
    this.stream.write(`CONNECT ${JSON.stringify(connectOptions)}\r\n`);
    await this.request(new Uint8Array(Buffer.from('PING\r\n')));
  }

  private readPlainInfo(): Promise<Socket> {
    return new Promise<Socket>((resolve, reject) => {
      const socket = connectNet({ host: "127.0.0.1", port: this.port });
      let buffer = Buffer.alloc(0);
      const timer = setTimeout(() => {
        socket.destroy();
        reject(new Error("NATS server sent no INFO line before TLS"));
      }, 5000);
      const onError = (error: Error): void => {
        clearTimeout(timer);
        reject(error);
      };
      const onData = (chunk: Buffer): void => {
        buffer = Buffer.concat([buffer, chunk]);
        const lineEnd = buffer.indexOf("\r\n");
        if (lineEnd < 0) return;
        clearTimeout(timer);
        socket.off("data", onData);
        socket.off("error", onError);
        const line = buffer.subarray(0, lineEnd).toString("utf8");
        if (!line.startsWith("INFO ")) {
          socket.destroy();
          reject(new Error(`expected NATS INFO before TLS, got ${line}`));
          return;
        }
        const parsed = parseInfo(line.slice(5));
        if (parsed === null) {
          socket.destroy();
          reject(new Error("NATS INFO line is not valid JSON"));
          return;
        }
        this.info = parsed;
        resolve(socket);
      };
      socket.on("data", onData);
      socket.once("error", onError);
    });
  }

  private request(data: Uint8Array): Promise<void> {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("NATS server did not answer PING")), 5000);
      const onLine = (line: string): void => {
        clearTimeout(timer);
        this.stream.off("data", probe);
        if (line.startsWith("PONG")) resolve();
        else if (line.startsWith("-ERR")) reject(new Error(line));
        else reject(new Error(`unexpected NATS reply ${line}`));
      };
      const probe = (chunk: Buffer): void => {
        for (const line of chunk.toString("utf8").split("\r\n")) {
          if (line === "PONG" || line.startsWith("-ERR")) onLine(line);
        }
      };
      this.stream.on("data", probe);
      this.stream.write(data);
    });
  }

  private onData(chunk: Buffer): void {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    for (;;) {
      const lineEnd = this.buffer.indexOf("\r\n");
      if (lineEnd < 0) return;
      const line = this.buffer.subarray(0, lineEnd).toString("utf8");
      if (line.startsWith("PING")) {
        this.buffer = this.buffer.subarray(lineEnd + 2);
        this.stream.write("PONG\r\n");
        continue;
      }
      if (line.startsWith("INFO ")) {
        this.buffer = this.buffer.subarray(lineEnd + 2);
        this.info = parseInfo(line.slice(5));
        continue;
      }
      if (line.startsWith("+OK") || line.startsWith("PONG") || line.startsWith("INFO")) {
        this.buffer = this.buffer.subarray(lineEnd + 2);
        continue;
      }
      if (line.startsWith("-ERR")) throw new Error(`NATS server error: ${line}`);
      if (!line.startsWith("MSG ") && !line.startsWith("HMSG ")) {
        this.buffer = this.buffer.subarray(lineEnd + 2);
        continue;
      }
      const parts = line.split(/\s+/);
      const isHeader = line.startsWith("HMSG ");
      const headerBytes = isHeader ? Number.parseInt(parts[parts.length - 2] ?? "0", 10) : 0;
      const totalBytes = Number.parseInt(parts[parts.length - 1] ?? "0", 10);
      const payloadStart = lineEnd + 2;
      if (this.buffer.length < payloadStart + totalBytes + 2) return;
      const body = this.buffer.subarray(payloadStart, payloadStart + totalBytes);
      this.buffer = this.buffer.subarray(payloadStart + totalBytes + 2);
      const message: Header = {
        subject: parts[1] ?? "",
        sid: parts[2] ?? "",
        reply: (isHeader ? parts.length === 6 : parts.length === 5) ? (parts[3] ?? "") : "",
        headers: headerBytes > 0 ? body.subarray(0, headerBytes).toString("utf8") : "",
        payload: headerBytes > 0 ? body.subarray(headerBytes) : body,
      };
      const waiterIndex = this.waiters.findIndex((entry) => entry.sid === message.sid);
      if (waiterIndex >= 0) {
        const waiter = this.waiters.splice(waiterIndex, 1)[0];
        waiter?.resolve(message);
      }
    }
  }

  async subscribe(subject: string): Promise<{ sid: string; next: () => Promise<Header> }> {
    this.sid += 1;
    const sid = `sid${this.sid}`;
    this.stream.write(`SUB ${subject} ${sid}\r\n`);
    return {
      sid,
      next: () =>
        new Promise<Header>((resolve, reject) => {
          const timer = setTimeout(() => reject(new Error(`no reply on ${subject}`)), 10000);
          this.waiters.push({
            sid,
            resolve: (message) => {
              clearTimeout(timer);
              resolve(message);
            },
          });
        }),
    };
  }

  async requestJson(subject: string, body: string): Promise<unknown> {
    const inbox = `_INBOX.cmse2e.${this.sid + 1}`;
    const subscription = await this.subscribe(inbox);
    const payload = Buffer.from(body);
    this.stream.write(`PUB ${subject} ${inbox} ${payload.length}\r\n${body}\r\n`);
    const message = await subscription.next();
    this.stream.write(`UNSUB ${subscription.sid}\r\n`);
    return JSON.parse(message.payload.toString("utf8")) as unknown;
  }

  async publishWithHeaders(subject: string, headers: string, payload: string): Promise<Header> {
    const inbox = `_INBOX.cmse2e.${this.sid + 1}`;
    const subscription = await this.subscribe(inbox);
    const headerBytes = Buffer.byteLength(headers);
    const payloadBytes = Buffer.byteLength(payload);
    this.stream.write(`HPUB ${subject} ${inbox} ${headerBytes} ${headerBytes + payloadBytes}\r\n${headers}${payload}\r\n`);
    const message = await subscription.next();
    this.stream.write(`UNSUB ${subscription.sid}\r\n`);
    return message;
  }

  close(): void {
    this.stream?.destroy();
  }
}

function streamConfig(spec: StreamSpec): Record<string, unknown> {
  return {
    name: spec.name,
    subjects: spec.subjects,
    retention: spec.retention,
    max_consumers: -1,
    max_msgs: spec.max_msgs,
    max_bytes: spec.max_bytes,
    discard: spec.discard,
    max_age: spec.max_age_ns,
    max_msgs_per_subject: -1,
    max_msg_size: -1,
    storage: spec.storage,
    num_replicas: spec.num_replicas,
    duplicate_window: spec.duplicate_window_ns ?? 120_000_000_000,
    allow_rollup_hdrs: spec.allow_rollup_hdrs,
    allow_direct: spec.allow_direct,
  };
}

function concretize(subject: string): string {
  return subject
    .split(".")
    .map((token) => (token === "*" ? "e2e" : token === ">" ? "e2e" : token))
    .join(".");
}

function hasError(response: unknown): string | null {
  if (typeof response !== "object" || response === null) return "response is not an object";
  const error = (response as { error?: { err_code?: number; description?: string } }).error;
  if (error === undefined) return null;
  return `error ${error.err_code ?? "?"}: ${error.description ?? "unknown"}`;
}

function parseInfo(json: string): ServerInfo | null {
  try {
    return JSON.parse(json) as ServerInfo;
  } catch {
    return null;
  }
}

function option(argv: readonly string[], flag: string): string {
  const index = argv.indexOf(flag);
  if (index < 0 || argv[index + 1] === undefined) throw new Error(`missing ${flag}`);
  return argv[index + 1] ?? "";
}

async function connectWithRetry(port: number, credentials: { user: string; password: string }, tls: TlsMaterial): Promise<NatsClient> {
  let lastError = "";
  for (let attempt = 0; attempt < 40; attempt += 1) {
    const client = new NatsClient(port, credentials, tls);
    try {
      await client.open();
      return client;
    } catch (error) {
      lastError = error instanceof Error ? error.message : String(error);
      client.close();
      await Bun.sleep(250);
    }
  }
  throw new Error(`NATS server did not answer on 127.0.0.1:${port}: ${lastError}`);
}

function headerBlock(): string {
  return "NATS/1.0\r\nNats-Msg-Id: e2e-probe-1\r\ntraceparent: 00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\r\nx-request-id: e2e-request\r\nx-cms-proto-type: cms.v1.E2EProbe\r\n\r\n";
}

async function verifyStreams(client: NatsClient, document: StreamsDocument): Promise<{ failures: string[]; checks: string[] }> {
  const failures: string[] = [];
  const checks: string[] = [];
  for (const spec of document.streams) {
    const created = await client.requestJson(`$JS.API.STREAM.CREATE.${spec.name}`, JSON.stringify(streamConfig(spec)));
    const createError = hasError(created);
    if (createError !== null) {
      failures.push(`stream ${spec.name} create: ${createError}`);
      continue;
    }
    const info = await client.requestJson(`$JS.API.STREAM.INFO.${spec.name}`, "");
    const infoError = hasError(info);
    if (infoError !== null) {
      failures.push(`stream ${spec.name} info: ${infoError}`);
      continue;
    }
    const config = (info as { config?: { retention?: string; discard?: string; allow_rollup_hdrs?: boolean; subjects?: string[] } }).config ?? {};
    if (config.retention !== spec.retention || config.discard !== spec.discard) {
      failures.push(`stream ${spec.name} retention/discard is ${config.retention}/${config.discard}, expected ${spec.retention}/${spec.discard}`);
      continue;
    }
    if (config.allow_rollup_hdrs !== spec.allow_rollup_hdrs) failures.push(`stream ${spec.name} allow_rollup_hdrs is ${String(config.allow_rollup_hdrs)}, expected ${String(spec.allow_rollup_hdrs)}`);
    const subject = concretize(spec.subjects[0] ?? "");
    const ackMessage = await client.publishWithHeaders(subject, headerBlock(), "e2e-payload");
    const ack = JSON.parse(ackMessage.payload.toString("utf8")) as { stream?: string; seq?: number; error?: { description?: string } };
    if (ack.error !== undefined) failures.push(`publish to ${problem(spec.name, subject)} failed: ${ack.error.description ?? "unknown"}`);
    else if (ack.stream !== spec.name || (ack.seq ?? 0) < 1) failures.push(`publish to ${subject} was not stored in ${spec.name}`);
    else checks.push(`${spec.name} (${spec.storage}/${spec.retention}/${spec.discard}) accepted ${subject} seq ${ack.seq} with mandatory headers`);
  }
  return { failures, checks };
}

function problem(name: string, subject: string): string {
  return `${name}:${subject}`;
}

async function main(argv: readonly string[]): Promise<number> {
  const root = option(argv, "--root");
  const port = Number.parseInt(option(argv, "--port"), 10);
  const credentials = { user: option(argv, "--user"), password: option(argv, "--pass") };
  const tls: TlsMaterial = {
    ca: readFileSync(option(argv, "--tls-ca")),
    cert: readFileSync(option(argv, "--tls-cert")),
    key: readFileSync(option(argv, "--tls-key")),
  };
  const document = JSON.parse(readFileSync(join(root, "deploy/nats/streams.json"), "utf8")) as StreamsDocument;
  const client = await connectWithRetry(port, credentials, tls);
  try {
    const verified = await verifyStreams(client, document);
    const checks = ["TLS handshake with client certificate (server INFO tls_required=true)", ...verified.checks];
    const failures = verified.failures;
    for (const check of checks) console.log(`  [ok]   nats ${check}`);
    for (const failure of failures) console.log(`  [!!]   nats ${failure}`);
    return failures.length === 0 ? 0 : 1;
  } finally {
    client.close();
  }
}

if (import.meta.main) {
  main(process.argv.slice(2)).then((code) => process.exit(code)).catch((error: unknown) => {
    console.error(`nats driver FAILED: ${error instanceof Error ? error.message : String(error)}`);
    process.exit(1);
  });
}
