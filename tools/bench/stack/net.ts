import { createHash, createHmac, randomBytes } from "node:crypto";
import { readFileSync } from "node:fs";
import { connect, type Socket } from "node:net";
import { connect as connectTls } from "node:tls";

const EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

interface HeaderMessage {
  subject: string;
  reply: string;
  headers: string;
  payload: Buffer;
}

interface Waiter {
  resolve: (message: HeaderMessage) => void;
  reject: (error: Error) => void;
  timer: ReturnType<typeof setTimeout>;
}

class NatsClient {
  private readonly socket: Socket;
  private readonly pending = new Map<string, Waiter>();
  private readonly inboxPrefix = randomBytes(6).toString("hex");
  private buffer: Buffer = Buffer.alloc(0);
  private nextSid = 0;
  private pongResolver: (() => void) | undefined;
  private pongRejecter: ((error: Error) => void) | undefined;

  private constructor(socket: Socket) {
    this.socket = socket;
    socket.on("data", (chunk: Buffer) => this.onData(chunk));
    socket.on("error", (error: Error) => this.fail(error));
    socket.on("close", () => this.fail(new Error("NATS connection closed")));
  }

  static async connect(urlText: string, tls: TlsFiles | undefined): Promise<NatsClient> {
    const url = new URL(urlText);
    const port = url.port === "" ? 4222 : Number.parseInt(url.port, 10);
    const isTls = url.protocol === "tls:";
    const raw = connect({ host: url.hostname, port });
    await new Promise<void>((resolve, reject) => {
      raw.once("connect", () => resolve());
      raw.once("error", (error: Error) => reject(error));
    });
    let socket: Socket = raw;
    if (isTls) {
      await readInfoLine(raw);
      const secure = connectTls({ ...tlsOptions(tls), socket: raw, servername: url.hostname });
      await new Promise<void>((resolve, reject) => {
        secure.once("secureConnect", () => resolve());
        secure.once("error", (error: Error) => reject(error));
      });
      socket = secure;
    }
    const client = new NatsClient(socket);
    const options: Record<string, unknown> = {
      verbose: false,
      pedantic: false,
      protocol: 1,
      version: "1.0.0",
      lang: "cms-proof",
      headers: true,
    };
    if (url.username !== "") {
      options.user = decodeURIComponent(url.username);
      options.pass = decodeURIComponent(url.password);
    }
    socket.write(`CONNECT ${JSON.stringify(options)}\r\n`);
    const pong = new Promise<void>((resolve, reject) => {
      client.pongResolver = resolve;
      client.pongRejecter = reject;
    });
    socket.write("PING\r\n");
    await pong;
    return client;
  }

  private fail(error: Error): void {
    this.pongRejecter?.(error);
    this.pongRejecter = undefined;
    for (const waiter of this.pending.values()) {
      clearTimeout(waiter.timer);
      waiter.reject(error);
    }
    this.pending.clear();
  }

  private onData(chunk: Buffer): void {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    for (;;) {
      const lineEnd = this.buffer.indexOf("\r\n");
      if (lineEnd < 0) {
        return;
      }
      const line = this.buffer.subarray(0, lineEnd).toString("utf8");
      if (line.startsWith("MSG ") || line.startsWith("HMSG ")) {
        const consumed = this.consumeMessage(line, lineEnd);
        if (consumed) {
          continue;
        }
        return;
      }
      this.buffer = this.buffer.subarray(lineEnd + 2);
      this.onLine(line);
    }
  }

  private consumeMessage(line: string, lineEnd: number): boolean {
    const parts = line.split(/\s+/);
    const isHeader = line.startsWith("HMSG ");
    const headerBytes = isHeader ? Number.parseInt(parts[parts.length - 2] ?? "0", 10) : 0;
    const totalBytes = Number.parseInt(parts[parts.length - 1] ?? "0", 10);
    const payloadStart = lineEnd + 2;
    if (this.buffer.length < payloadStart + totalBytes + 2) {
      return false;
    }
    const body = this.buffer.subarray(payloadStart, payloadStart + totalBytes);
    this.buffer = this.buffer.subarray(payloadStart + totalBytes + 2);
    const replyIndex = isHeader ? parts.length - 3 : parts.length - 2;
    const reply = replyIndex >= 3 ? (parts[3] ?? "") : "";
    const message: HeaderMessage = {
      subject: parts[1] ?? "",
      reply,
      headers: headerBytes > 0 ? body.subarray(0, headerBytes).toString("utf8") : "",
      payload: headerBytes > 0 ? body.subarray(headerBytes) : body,
    };
    const sid = parts[2] ?? "";
    const waiter = this.pending.get(sid);
    if (waiter !== undefined) {
      this.pending.delete(sid);
      clearTimeout(waiter.timer);
      waiter.resolve(message);
    }
    return true;
  }

  private onLine(line: string): void {
    if (line === "PING") {
      this.socket.write("PONG\r\n");
    } else if (line === "PONG") {
      const resolve = this.pongResolver;
      this.pongResolver = undefined;
      resolve?.();
    } else if (line.startsWith("-ERR")) {
      const error = new Error(`NATS error: ${line.slice(4).trim()}`);
      this.pongRejecter?.(error);
      this.pongRejecter = undefined;
      this.fail(error);
    }
  }

  async request(subject: string, payload: unknown): Promise<Record<string, unknown>> {
    const sid = `s${++this.nextSid}`;
    const inbox = `_INBOX.${this.inboxPrefix}.${this.nextSid}`;
    const body = Buffer.from(JSON.stringify(payload));
    const response = new Promise<HeaderMessage>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(sid);
        reject(new Error(`NATS request ${subject} timed out`));
      }, 15000);
      this.pending.set(sid, { resolve, reject, timer });
    });
    this.socket.write(`SUB ${inbox} ${sid}\r\n`);
    this.socket.write(`UNSUB ${sid} 1\r\n`);
    this.socket.write(`PUB ${subject} ${inbox} ${body.length}\r\n`);
    this.socket.write(body);
    this.socket.write("\r\n");
    const message = await response;
    const text = message.payload.toString("utf8");
    if (text.trim() === "") {
      return {};
    }
    return JSON.parse(text) as Record<string, unknown>;
  }

  close(): void {
    this.socket.end();
  }
}

async function readInfoLine(socket: Socket): Promise<void> {
  let buffer = Buffer.alloc(0);
  await new Promise<void>((resolve, reject) => {
    const onData = (chunk: Buffer): void => {
      buffer = Buffer.concat([buffer, chunk]);
      if (buffer.indexOf("\r\n") >= 0) {
        socket.off("data", onData);
        socket.off("error", onError);
        resolve();
      }
    };
    const onError = (error: Error): void => {
      socket.off("data", onData);
      reject(error);
    };
    socket.on("data", onData);
    socket.once("error", onError);
  });
}

interface TlsFiles {
  caFile: string;
  certFile: string;
  keyFile: string;
}

function tlsOptions(files: TlsFiles | undefined): { ca: Buffer; cert: Buffer; key: Buffer } {
  if (files === undefined) {
    throw new Error("tls:// NATS requires --ca-file, --cert-file and --key-file");
  }
  return {
    ca: readFileSync(files.caFile),
    cert: readFileSync(files.certFile),
    key: readFileSync(files.keyFile),
  };
}

function optionalTlsFiles(argv: readonly string[]): TlsFiles | undefined {
  if (!argv.includes("--ca-file")) {
    return undefined;
  }
  return {
    caFile: option(argv, "--ca-file"),
    certFile: option(argv, "--cert-file"),
    keyFile: option(argv, "--key-file"),
  };
}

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

function option(argv: readonly string[], flag: string): string {
  const index = argv.indexOf(flag);
  const value = index >= 0 ? argv[index + 1] : undefined;
  if (value === undefined) {
    throw new Error(`missing ${flag}`);
  }
  return value;
}

function streamConfig(spec: StreamSpec): Record<string, unknown> {
  return {
    name: spec.name,
    subjects: spec.subjects,
    retention: spec.retention,
    max_msgs: spec.max_msgs,
    max_bytes: spec.max_bytes,
    discard: spec.discard,
    max_age: spec.max_age_ns,
    max_msgs_per_subject: -1,
    max_msg_size: -1,
    storage: spec.storage,
    num_replicas: spec.num_replicas,
    duplicate_window: spec.duplicate_window_ns ?? 0,
    allow_rollup_hdrs: spec.allow_rollup_hdrs,
    allow_direct: spec.allow_direct,
  };
}

const COMPARE_KEYS = [
  "subjects",
  "retention",
  "max_msgs",
  "max_bytes",
  "discard",
  "max_age",
  "storage",
  "num_replicas",
  "duplicate_window",
  "allow_rollup_hdrs",
  "allow_direct",
] as const;

function configMatches(expected: Record<string, unknown>, actual: unknown): boolean {
  if (typeof actual !== "object" || actual === null) {
    return false;
  }
  const record = actual as Record<string, unknown>;
  for (const key of COMPARE_KEYS) {
    const left = expected[key];
    const right = record[key];
    if (key === "subjects") {
      const leftList = Array.isArray(left) ? left.map(String).sort() : [];
      const rightList = Array.isArray(right) ? right.map(String).sort() : [];
      if (JSON.stringify(leftList) !== JSON.stringify(rightList)) {
        return false;
      }
      continue;
    }
    if (left !== right) {
      return false;
    }
  }
  return true;
}

function apiErrorText(response: Record<string, unknown>): string {
  const error = response.error;
  if (typeof error === "object" && error !== null) {
    const record = error as Record<string, unknown>;
    return `${record.code ?? "?"}/${record.err_code ?? "?"} ${record.description ?? ""}`.trim();
  }
  return "";
}

async function createStreams(argv: readonly string[]): Promise<void> {
  const streamsPath = option(argv, "--streams");
  const url = option(argv, "--url");
  const document = JSON.parse(readFileSync(streamsPath, "utf8")) as StreamsDocument;
  const client = await NatsClient.connect(url, optionalTlsFiles(argv));
  try {
    for (const spec of document.streams) {
      const expected = streamConfig(spec);
      const info = await client.request(`$JS.API.STREAM.INFO.${spec.name}`, {});
      let action = "exists";
      if (apiErrorText(info) !== "") {
        const created = await client.request(`$JS.API.STREAM.CREATE.${spec.name}`, expected);
        if (apiErrorText(created) !== "") {
          throw new Error(`create ${spec.name} failed: ${apiErrorText(created)}`);
        }
        action = "created";
      } else if (!configMatches(expected, info.config)) {
        const updated = await client.request(`$JS.API.STREAM.UPDATE.${spec.name}`, expected);
        if (apiErrorText(updated) !== "") {
          throw new Error(`update ${spec.name} failed: ${apiErrorText(updated)}`);
        }
        action = "updated";
      }
      const verified = await client.request(`$JS.API.STREAM.INFO.${spec.name}`, {});
      if (apiErrorText(verified) !== "" || !configMatches(expected, verified.config)) {
        throw new Error(`stream ${spec.name} config mismatch after ${action}`);
      }
      console.log(`nats stream ${spec.name}: ${action}`);
    }
  } finally {
    client.close();
  }
}

async function streamStatus(argv: readonly string[]): Promise<void> {
  const url = option(argv, "--url");
  const client = await NatsClient.connect(url, optionalTlsFiles(argv));
  try {
    const jobs = await client.request("$JS.API.STREAM.INFO.CMS_JUDGE_JOBS", {});
    const events = await client.request("$JS.API.STREAM.INFO.CMS_JUDGE_EVENTS", {
      subjects_filter: "cms.judge.events.>",
    });
    const consumer = await client.request("$JS.API.CONSUMER.INFO.CMS_JUDGE_JOBS.judge-workers", {});
    const consumerError = apiErrorText(consumer);
    const summary = {
      jobs: {
        error: apiErrorText(jobs) || null,
        state: jobs.state ?? null,
      },
      events: {
        error: apiErrorText(events) || null,
        state: events.state ?? null,
      },
      consumer:
        consumerError === ""
          ? {
              delivered: consumer.delivered ?? null,
              ack_floor: consumer.ack_floor ?? null,
              num_ack_pending: consumer.num_ack_pending ?? null,
              num_pending: consumer.num_pending ?? null,
              num_redelivered: consumer.num_redelivered ?? null,
            }
          : null,
      consumer_error: consumerError || null,
    };
    console.log(JSON.stringify(summary));
  } finally {
    client.close();
  }
}

function sha256Hex(data: string | Uint8Array): string {
  return createHash("sha256").update(data).digest("hex");
}

function hmac(key: Buffer | string, data: string): Buffer {
  return createHmac("sha256", key).update(data).digest();
}

function encodePath(path: string): string {
  return path
    .split("/")
    .map((segment) =>
      encodeURIComponent(segment).replace(
        /[!'()*]/g,
        (ch) => `%${ch.charCodeAt(0).toString(16).toUpperCase()}`,
      ),
    )
    .join("/");
}

function signedHeaders(
  method: string,
  host: string,
  path: string,
  body: Uint8Array,
  accessKey: string,
  secretKey: string,
  region: string,
): Record<string, string> {
  const now = new Date();
  const amzDate = now.toISOString().replace(/[-:]/g, "").replace(/\.\d{3}Z$/, "Z");
  const dateStamp = amzDate.slice(0, 8);
  const payloadHash = method === "GET" ? EMPTY_SHA256 : sha256Hex(body);
  const canonicalHeaders =
    `host:${host}\n` +
    `x-amz-content-sha256:${payloadHash}\n` +
    `x-amz-date:${amzDate}\n`;
  const signed = "host;x-amz-content-sha256;x-amz-date";
  const canonicalRequest =
    `${method}\n${path}\n\n${canonicalHeaders}\n${signed}\n${payloadHash}`;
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

async function putObject(argv: readonly string[]): Promise<void> {
  const endpoint = option(argv, "--endpoint").replace(/\/+$/, "");
  const region = option(argv, "--region");
  const bucket = option(argv, "--bucket");
  const key = option(argv, "--key");
  const file = option(argv, "--file");
  const caFile = argv.includes("--ca-file") ? option(argv, "--ca-file") : "";
  const tls = caFile === "" ? undefined : { ca: readFileSync(caFile) };
  const accessKey = process.env.AWS_ACCESS_KEY_ID ?? "";
  const secretKey = process.env.AWS_SECRET_ACCESS_KEY ?? "";
  if (accessKey === "" || secretKey === "") {
    throw new Error("AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY are required");
  }
  const url = new URL(endpoint);
  const host = url.host;
  const path = `/${encodePath(`${bucket}/${key}`)}`;
  const body = new Uint8Array(readFileSync(file));
  const digest = sha256Hex(body);
  const put = await fetch(`${endpoint}${path}`, {
    method: "PUT",
    headers: signedHeaders("PUT", host, path, body, accessKey, secretKey, region),
    body,
    ...(tls === undefined ? {} : { tls }),
  });
  const putText = await put.text();
  if (put.status !== 200) {
    throw new Error(`PUT ${path} returned HTTP ${put.status}: ${putText.slice(0, 160)}`);
  }
  const get = await fetch(`${endpoint}${path}`, {
    method: "GET",
    headers: signedHeaders("GET", host, path, new Uint8Array(), accessKey, secretKey, region),
    ...(tls === undefined ? {} : { tls }),
  });
  const received = new Uint8Array(await get.arrayBuffer());
  const receivedDigest = sha256Hex(received);
  const summary = {
    bucket,
    key,
    size: body.length,
    sha256: digest,
    put_status: put.status,
    get_status: get.status,
    verified: get.status === 200 && receivedDigest === digest,
  };
  console.log(JSON.stringify(summary));
  if (!summary.verified) {
    throw new Error(`s3 round-trip mismatch: got ${receivedDigest}, expected ${digest}`);
  }
}

async function main(argv: readonly string[]): Promise<number> {
  const command = argv[0] ?? "";
  if (command === "nats-create") {
    await createStreams(argv.slice(1));
  } else if (command === "nats-status") {
    await streamStatus(argv.slice(1));
  } else if (command === "s3-put") {
    await putObject(argv.slice(1));
  } else {
    throw new Error(`usage: net.ts nats-create|nats-status|s3-put [flags]`);
  }
  return 0;
}

if (import.meta.main) {
  main(process.argv.slice(2))
    .then((code) => process.exit(code))
    .catch((error: unknown) => {
      console.error(error instanceof Error ? error.message : String(error));
      process.exit(1);
    });
}
