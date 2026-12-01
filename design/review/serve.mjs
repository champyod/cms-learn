/* The instrument's server: one address, three mappings, no query string.
 *
 *   bun design/review/serve.mjs [--port 8766] [--root <repo>] [--fonts <dir>]
 *
 * `/` answers with index.html, `/current` with current.txt and `/answers` with answers.json,
 * so the page keeps one address and advancing the review is a one-number edit. When a directory
 * of preview-only faces is given it is served under `/preview-fonts/`; nothing about it is written
 * into the tracked page.
 *
 * `--host` defaults to loopback. Pass the address of a private network interface to reach the
 * instrument from another device on that network; the record is readable, so the address decides
 * who can read it.
 */
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { dirname, extname, join, normalize, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const arg = (name, fallback) => {
  const at = process.argv.indexOf(`--${name}`);
  return at === -1 ? fallback : process.argv[at + 1];
};

const root = resolve(arg("root", join(here, "..", "..")));
const port = Number(arg("port", "8766"));
const host = arg("host", "127.0.0.1");
const fontDir = arg("fonts", "");
const review = join(root, "design/review");

const TYPES = { html: "text/html; charset=utf-8", js: "text/javascript; charset=utf-8", json: "application/json; charset=utf-8", txt: "text/plain; charset=utf-8", css: "text/css; charset=utf-8", ttf: "font/ttf", otf: "font/otf", svg: "image/svg+xml" };
const ROUTES = { "/": join(review, "index.html"), "/index.html": join(review, "index.html"), "/current": join(review, "current.txt"), "/answers": join(review, "answers.json") };
const FONT_LINK = '<link rel="stylesheet" href="/preview-fonts/fonts.css">';

const server = createServer(async (req, res) => {
  const url = new URL(req.url, "http://localhost");
  const send = (body, type) => { res.writeHead(200, { "content-type": type, "cache-control": "no-store" }); res.end(body); };

  if (fontDir && url.pathname.startsWith("/preview-fonts/")) {
    try { send(await readFile(join(fontDir, normalize(url.pathname.slice("/preview-fonts/".length)))), "application/octet-stream"); }
    catch { res.writeHead(404).end("no such face"); }
    return;
  }
  const path = ROUTES[url.pathname] ?? join(root, normalize(url.pathname).replace(/^(\.\.[/\\])+/, ""));
  try {
    let body = await readFile(path);
    if (path === ROUTES["/"] && fontDir) body = Buffer.from(body.toString("utf8").replace("</head>", `${FONT_LINK}</head>`));
    send(body, TYPES[extname(path).slice(1)] || "application/octet-stream");
  } catch {
    res.writeHead(404, { "content-type": "text/plain" });
    res.end(`not found: ${url.pathname}`);
  }
});

server.listen(port, host, () => console.log(`instrument at http://${host}:${port}/ (root ${root})`));
