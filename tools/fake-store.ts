#!/usr/bin/env bun
// The local S3 stand-in the objects gate points its client at. It binds loopback only, serves one seeded
// object, stores PUT bodies and answers a missing key with the S3 XML error. Bun's fetch already decodes
// a chunked transfer encoding, and a body still framed as aws-chunked is decoded from its chunks.
import { writeFileSync } from "node:fs";

const port = Number(process.argv[2]);
const ready = process.argv[3];
if (!Number.isInteger(port) || ready === undefined) {
  console.error("usage: bun run tools/fake-store.ts <port> <ready-file>");
  process.exit(2);
}

const objects = new Map<string, Uint8Array>();
objects.set("tasks/alpha/statement.th.md", new TextEncoder().encode("ผลรวมของช่วงข้อมูล"));
const MISSING = new TextEncoder().encode(
  "<?xml version='1.0'?><Error><Code>NoSuchKey</Code><Message>missing</Message></Error>",
);

const keyOf = (url: URL): string => url.pathname.replace(/^\//, "").split("/").slice(1).join("/");

function looksChunked(data: Uint8Array): boolean {
  if (data.length < 4) return false;
  const head = new TextDecoder().decode(data.slice(0, 12));
  return /^[0-9A-Fa-f]{1,8}\r\n/.test(head) && data[data.length - 4] === 13 && data[data.length - 3] === 10 &&
    data[data.length - 2] === 13 && data[data.length - 1] === 10;
}

function dechunk(data: Uint8Array): Uint8Array {
  const chunks: Uint8Array[] = [];
  let position = 0;
  const find = (needle: number[], from: number): number => {
    for (let i = from; i <= data.length - needle.length; i++) {
      let hit = true;
      for (let j = 0; j < needle.length; j++) if (data[i + j] !== needle[j]) { hit = false; break; }
      if (hit) return i;
    }
    return -1;
  };
  for (;;) {
    const end = find([13, 10], position);
    if (end < 0) break;
    const size = parseInt(new TextDecoder().decode(data.slice(position, end)).split(";")[0].trim() || "0", 16);
    position = end + 2;
    if (size === 0) break;
    chunks.push(data.slice(position, position + size));
    position += size + 2;
  }
  const total = chunks.reduce((sum, chunk) => sum + chunk.length, 0);
  const body = new Uint8Array(total);
  let offset = 0;
  for (const chunk of chunks) { body.set(chunk, offset); offset += chunk.length; }
  return body;
}

async function requestBody(request: Request): Promise<Uint8Array> {
  let body = new Uint8Array(await request.arrayBuffer());
  while (looksChunked(body)) body = dechunk(body);
  return body;
}

function reply(body: Uint8Array, status: number, kind = "text/markdown"): Response {
  return new Response(body, {
    status,
    headers: {
      "Content-Type": kind,
      "Content-Length": String(body.length),
      ETag: '"cms-learn-gate"',
    },
  });
}

const server = Bun.serve({
  hostname: "127.0.0.1",
  port,
  async fetch(request: Request): Promise<Response> {
    const key = keyOf(new URL(request.url));
    if (request.method === "GET") {
      const body = objects.get(key);
      return body === undefined ? reply(MISSING, 404, "application/xml") : reply(body, 200);
    }
    if (request.method === "PUT") {
      objects.set(key, await requestBody(request));
      return reply(new Uint8Array(0), 200);
    }
    if (request.method === "DELETE") {
      objects.delete(key);
      return reply(new Uint8Array(0), 204, "text/plain");
    }
    return reply(new Uint8Array(0), 405, "text/plain");
  },
});

writeFileSync(ready, "");
process.on("SIGTERM", () => { server.stop(true); process.exit(0); });
