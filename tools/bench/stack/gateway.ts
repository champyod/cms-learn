import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { envRequired, requireCommand, run } from "./lib.ts";

export interface GatewayTarget {
  origin: string;
  base: string;
  curlArgs: string[];
}

export function gatewayTarget(): GatewayTarget {
  const domain = envRequired("DOMAIN");
  const origin = `https://${domain}`;
  const base = (process.env.CMS_PROOF_BASE_URL ?? origin).replace(/\/+$/, "");
  const curlArgs: string[] = [];
  const baseUrl = new URL(base);
  const resolveIp = process.env.CMS_PROOF_RESOLVE_IP ?? "127.0.0.1";
  if (resolveIp !== "" && baseUrl.hostname === domain) {
    const port = baseUrl.port === "" ? (baseUrl.protocol === "https:" ? "443" : "80") : baseUrl.port;
    curlArgs.push("--resolve", `${domain}:${port}:${resolveIp}`);
  }
  if (process.env.CMS_PROOF_INSECURE === "1") {
    curlArgs.push("-k");
  }
  const caCert = process.env.CMS_PROOF_CA_CERT;
  if (caCert !== undefined && caCert !== "") {
    curlArgs.push("--cacert", caCert);
  }
  return { origin, base, curlArgs };
}

export interface SseEvent {
  event: string;
  id: string;
  data: string;
  json?: unknown;
}

export interface ApiResponse {
  status: number;
  body: string;
  json?: unknown;
}

export interface StreamResult {
  events: SseEvent[];
  endedBy: string;
  stderr: string;
}

function readCookieJar(path: string): Map<string, string> {
  const cookies = new Map<string, string>();
  if (!existsSync(path)) {
    return cookies;
  }
  for (const raw of readFileSync(path, "utf8").split(/\r?\n/)) {
    const line = raw.trim();
    if (line === "" || (line.startsWith("#") && !line.startsWith("#HttpOnly_"))) {
      continue;
    }
    const fields = raw.split("\t");
    if (fields.length >= 7) {
      cookies.set(fields[5] ?? "", fields[6] ?? "");
    }
  }
  return cookies;
}

function parseJson(text: string): unknown {
  if (text.trim() === "") {
    return undefined;
  }
  try {
    return JSON.parse(text) as unknown;
  } catch {
    return undefined;
  }
}

export class GatewaySession {
  private readonly workDir: string;
  private readonly jar: string;
  private readonly target: GatewayTarget;

  private constructor(workDir: string, jar: string, target: GatewayTarget) {
    this.workDir = workDir;
    this.jar = jar;
    this.target = target;
  }

  static login(email: string, password: string): GatewaySession {
    requireCommand("curl");
    const target = gatewayTarget();
    const workDir = mkdtempSync(join(tmpdir(), "cms-gateway-"));
    const jar = join(workDir, "cookies.txt");
    const bodyPath = join(workDir, "login.body");
    const result = run("curl", [
      "-sS",
      ...target.curlArgs,
      "-c",
      jar,
      "-b",
      jar,
      "-o",
      bodyPath,
      "-w",
      "%{http_code}",
      "-H",
      `Origin: ${target.origin}`,
      "--data-urlencode",
      `email=${email}`,
      "--data-urlencode",
      `password=${password}`,
      `${target.base}/auth/password`,
    ]);
    if (result.exitCode !== 0) {
      throw new Error(`curl login failed: ${result.stderr.trim().slice(0, 300)}`);
    }
    const status = Number.parseInt(result.stdout.trim(), 10);
    const cookies = readCookieJar(jar);
    const session = new GatewaySession(workDir, jar, target);
    if (status !== 303 || !cookies.has("__Host-cms_session") || !cookies.has("__Host-cms_csrf")) {
      session.dispose();
      throw new Error(
        `gateway login returned HTTP ${status} with cookies [${[...cookies.keys()].join(", ")}]`,
      );
    }
    return session;
  }

  get origin(): string {
    return this.target.origin;
  }

  get baseUrl(): string {
    return this.target.base;
  }

  csrfToken(): string {
    return readCookieJar(this.jar).get("__Host-cms_csrf") ?? "";
  }

  request(
    method: string,
    path: string,
    options: { json?: unknown; idempotencyKey?: string } = {},
  ): ApiResponse {
    const bodyPath = join(this.workDir, "response.body");
    const args = [
      "-sS",
      ...this.target.curlArgs,
      "-c",
      this.jar,
      "-b",
      this.jar,
      "-o",
      bodyPath,
      "-w",
      "%{http_code}",
      "-H",
      "Accept: application/json",
    ];
    if (method !== "GET") {
      args.push("-X", method, "-H", `Origin: ${this.target.origin}`);
      const csrf = this.csrfToken();
      if (csrf !== "") {
        args.push("-H", `X-CSRF-Token: ${csrf}`);
      }
    }
    if (options.json !== undefined) {
      args.push("-H", "Content-Type: application/json", "--data-binary", JSON.stringify(options.json));
    }
    if (options.idempotencyKey !== undefined) {
      args.push("-H", `Idempotency-Key: ${options.idempotencyKey}`);
    }
    args.push(`${this.target.base}${path}`);
    const result = run("curl", args);
    if (result.exitCode !== 0) {
      throw new Error(`gateway ${method} ${path} failed: ${result.stderr.trim().slice(0, 300)}`);
    }
    const status = Number.parseInt(result.stdout.trim(), 10);
    const body = existsSync(bodyPath) ? readFileSync(bodyPath, "utf8") : "";
    return { status, body, json: parseJson(body) };
  }

  async stream(path: string, options: { timeoutMs: number; stopOn?: string[] }): Promise<StreamResult> {
    requireCommand("curl");
    const timeoutSeconds = Math.max(1, Math.ceil(options.timeoutMs / 1000));
    const stopOn = new Set(options.stopOn ?? ["run", "system_failed"]);
    const args = [
      "-sS",
      "-N",
      ...this.target.curlArgs,
      "-b",
      this.jar,
      "-H",
      "Accept: text/event-stream",
      "--max-time",
      String(timeoutSeconds),
      `${this.target.base}${path}`,
    ];
    const proc = Bun.spawn(["curl", ...args], { stdout: "pipe", stderr: "pipe" });
    const reader = proc.stdout.getReader();
    const decoder = new TextDecoder();
    const events: SseEvent[] = [];
    let pending = "";
    let frameEvent = "";
    let frameId = "";
    let frameData: string[] = [];
    let endedBy = "closed";
    let stopped = false;
    for (;;) {
      const chunk = await reader.read();
      if (chunk.done) {
        break;
      }
      pending += decoder.decode(chunk.value, { stream: true });
      const lines = pending.split(/\r?\n/);
      pending = lines.pop() ?? "";
      for (const line of lines) {
        if (line === "") {
          if (frameEvent !== "" || frameData.length > 0) {
            const data = frameData.join("\n");
            const event: SseEvent = { event: frameEvent, id: frameId, data, json: parseJson(data) };
            events.push(event);
            if (stopOn.has(event.event)) {
              endedBy = event.event;
              stopped = true;
            }
          }
          frameEvent = "";
          frameId = "";
          frameData = [];
          continue;
        }
        if (line.startsWith(":")) {
          continue;
        }
        if (line.startsWith("event:")) {
          frameEvent = line.slice(6).trim();
        } else if (line.startsWith("id:")) {
          frameId = line.slice(3).trim();
        } else if (line.startsWith("data:")) {
          frameData.push(line.slice(5).trimStart());
        }
      }
      if (stopped) {
        proc.kill();
      }
    }
    await proc.exited;
    const stderr = await new Response(proc.stderr).text();
    return { events, endedBy, stderr };
  }

  dispose(): void {
    rmSync(this.workDir, { recursive: true, force: true });
  }
}

export function postJson(
  session: GatewaySession,
  path: string,
  payload: unknown,
  idempotencyKey: string,
): ApiResponse {
  return session.request("POST", path, { json: payload, idempotencyKey });
}
