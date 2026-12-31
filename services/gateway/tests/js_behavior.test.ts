import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

class HTMLElement {
  tagName: string;
  children: HTMLElement[] = [];
  attributes = new Map<string, string>();
  dataset: Record<string, string> = {};
  listeners = new Map<string, Array<(event: unknown) => void>>();
  textContent = "";
  className = "";
  disabled = false;
  hidden = false;
  classList = {
    add: (name: string) => {
      const classes = new Set(this.className.split(/\s+/).filter(Boolean));
      classes.add(name);
      this.className = [...classes].join(" ");
    },
    contains: (name: string) => this.className.split(/\s+/).includes(name),
  };

  constructor(tagName: string) {
    this.tagName = tagName.toUpperCase();
  }

  setAttribute(name: string, value: string): void {
    this.attributes.set(name, value);
    if (name.startsWith("data-")) {
      const key = name
        .slice(5)
        .replace(/-([a-z])/g, (_, letter: string) => letter.toUpperCase());
      this.dataset[key] = value;
    }
  }

  getAttribute(name: string): string | null {
    return this.attributes.get(name) ?? null;
  }

  removeAttribute(name: string): void {
    this.attributes.delete(name);
  }

  append(...nodes: HTMLElement[]): void {
    for (const node of nodes) this.appendChild(node);
  }

  appendChild(node: HTMLElement): HTMLElement {
    this.children.push(node);
    return node;
  }

  addEventListener(type: string, handler: (event: unknown) => void): void {
    const list = this.listeners.get(type) ?? [];
    list.push(handler);
    this.listeners.set(type, list);
  }

  dispatch(type: string, event: Record<string, unknown> = {}): void {
    for (const handler of this.listeners.get(type) ?? []) handler(event);
  }

  async dispatchAsync(type: string, event: Record<string, unknown> = {}): Promise<void> {
    for (const handler of this.listeners.get(type) ?? []) {
      await handler(event);
    }
  }

  focus(): void {}

  matches(selector: string): boolean {
    if (selector.startsWith("#")) {
      return this.getAttribute("id") === selector.slice(1);
    }
    if (selector === "form[data-confirm]") {
      return this.tagName === "FORM" && this.dataset.confirm !== undefined;
    }
    if (selector === "[data-passkey]") {
      return this.dataset.passkey !== undefined;
    }
    if (selector === 'button[type="submit"]') {
      return this.tagName === "BUTTON" && this.getAttribute("type") === "submit";
    }
    if (selector === 'input[name="idempotency_key"]') {
      return this.tagName === "INPUT" && this.getAttribute("name") === "idempotency_key";
    }
    if (selector === "[data-verdict-status]") {
      return this.dataset.verdictStatus !== undefined;
    }
    if (selector.startsWith("[")) {
      return false;
    }
    return this.tagName === selector.toUpperCase();
  }

  querySelectorAll(selector: string): HTMLElement[] {
    const found: HTMLElement[] = [];
    const visit = (node: HTMLElement): void => {
      for (const child of node.children) {
        if (child.matches(selector)) found.push(child);
        visit(child);
      }
    };
    visit(this);
    return found;
  }

  querySelector(selector: string): HTMLElement | null {
    return this.querySelectorAll(selector)[0] ?? null;
  }
}

class HTMLButtonElement extends HTMLElement {
  constructor() {
    super("button");
  }
}

class HTMLInputElement extends HTMLElement {
  value = "";
  constructor() {
    super("input");
  }
}

class HTMLFormElement extends HTMLElement {
  defaultPrevented = false;
  constructor() {
    super("form");
  }
  preventDefault(): void {
    this.defaultPrevented = true;
  }
}

class MockDocument extends HTMLElement {
  readyState = "complete";
  body = new HTMLElement("body");
  activeElement: HTMLElement | null = null;
  constructor() {
    super("document");
  }
  createElement(tag: string): HTMLElement {
    if (tag === "button") return new HTMLButtonElement();
    if (tag === "input") return new HTMLInputElement();
    if (tag === "form") return new HTMLFormElement();
    return new HTMLElement(tag);
  }
  getElementById(id: string): HTMLElement | null {
    return this.querySelectorAll(`#${id}`)[0] ?? null;
  }
}

class FakeEventSource extends HTMLElement {
  static instances: FakeEventSource[] = [];
  url: string;
  closed = false;
  constructor(url: string) {
    super("eventsource");
    this.url = url;
    FakeEventSource.instances.push(this);
  }
  emit(type: string, event: Record<string, unknown>): void {
    this.dispatch(type, event);
  }
  close(): void {
    this.closed = true;
  }
}

const root = join(import.meta.dir, "..", "..", "..");
const publicDir = join(root, "web", "public");

function runScript(
  file: string,
  document: MockDocument,
  extras: Record<string, unknown> = {},
): void {
  const code = readFileSync(join(publicDir, file), "utf8");
  const names = [
    "document",
    "window",
    "EventSource",
    "HTMLElement",
    "HTMLButtonElement",
    "HTMLInputElement",
    "HTMLFormElement",
    "navigator",
    "fetch",
  ];
  const values = [
    document,
    extras.window ?? { confirm: () => true, setTimeout: () => 0 },
    extras.EventSource ?? FakeEventSource,
    HTMLElement,
    HTMLButtonElement,
    HTMLInputElement,
    HTMLFormElement,
    extras.navigator ?? { credentials: undefined },
    extras.fetch ?? (() => Promise.reject(new Error("unexpected fetch"))),
  ];
  const factory = new Function(...names, code);
  factory(...values);
}

async function testVerdictJs(): Promise<void> {
  FakeEventSource.instances = [];
  const document = new MockDocument();
  const initial = new HTMLElement("section");
  initial.setAttribute("id", "verdict-panel");
  initial.dataset.stream = "";
  document.appendChild(initial);
  let probeStatus = 204;
  const fetch = async () => ({ status: probeStatus, ok: probeStatus === 204 });
  runScript("verdict.js", document, {
    window: { EventSource: FakeEventSource },
    fetch,
  });
  assert.equal(FakeEventSource.instances.length, 0, "empty stream does not connect");

  const swapped = new HTMLElement("section");
  swapped.setAttribute("id", "verdict-panel");
  swapped.dataset.stream = "/submissions/sub-1/stream";
  document.appendChild(swapped);
  document.dispatch("htmx:afterSwap", {});
  assert.equal(FakeEventSource.instances.length, 1, "afterSwap binds the new panel");
  assert.equal(FakeEventSource.instances[0].url, "/submissions/sub-1/stream");
  document.dispatch("htmx:afterSettle", {});
  assert.equal(FakeEventSource.instances.length, 1, "afterSettle does not double connect");

  const events = FakeEventSource.instances[0];
  events.emit("test", {
    data: JSON.stringify({ test: { index: 1, verdict: "wrong_format", time_ms: 5, memory_kb: 9 } }),
  });
  const rows = swapped.querySelectorAll("tbody");
  assert.equal(rows.length, 1, "test event creates a table body");
  const cells = rows[0].querySelectorAll("td");
  assert.deepEqual(
    cells.map((cell) => cell.textContent),
    ["Test 1", "Wrong output format", "5", "9"],
    "verdict label map matches schema codes",
  );

  const beforeSwap: Record<string, unknown> = {
    detail: { xhr: { status: 400 }, shouldSwap: false, isError: true },
  };
  document.dispatch("htmx:beforeSwap", beforeSwap);
  assert.equal((beforeSwap.detail as Record<string, unknown>).shouldSwap, true);
  assert.equal((beforeSwap.detail as Record<string, unknown>).isError, false);

  events.emit("run", { data: JSON.stringify({ run_state: "running" }) });
  const status = swapped.querySelector("[data-verdict-status]");
  assert.equal(status?.textContent, "Judging in progress");
  events.emit("error", {});
  await new Promise((resolve) => setTimeout(resolve, 0));
  assert.equal(status?.textContent, "Judge stream reconnecting.");
  events.emit("open", {});
  assert.equal(status?.textContent, "Judge stream live.");
  probeStatus = 429;
  events.emit("error", {});
  await new Promise((resolve) => setTimeout(resolve, 0));
  assert.equal(events.closed, true, "terminal capacity error closes the stream");
  assert.match(status?.textContent ?? "", /Judge stream is busy/);
  assert.doesNotMatch(status?.textContent ?? "", /reconnecting/);
}

async function testVerdictLocalization(): Promise<void> {
  FakeEventSource.instances = [];
  const document = new MockDocument();
  const panel = new HTMLElement("section");
  panel.setAttribute("id", "verdict-panel");
  panel.dataset.stream = "/submissions/sub-1/stream";
  panel.dataset.locale = "th";
  document.appendChild(panel);
  runScript("verdict.js", document, {
    window: { EventSource: FakeEventSource },
    fetch: async () => ({ status: 204, ok: true }),
  });
  assert.equal(FakeEventSource.instances.length, 1, "thai panel connects");
  const events = FakeEventSource.instances[0];
  events.emit("snapshot", {
    data: JSON.stringify({
      state: "finished",
      tests: [{ index: 1, verdict: "ok", time_ms: 3, memory_kb: 4 }],
    }),
  });
  const status = panel.querySelector("[data-verdict-status]");
  assert.equal(status?.textContent, "เสร็จแล้ว", "thai snapshot state label");
  const rows = panel.querySelectorAll("tbody");
  assert.equal(rows.length, 1, "snapshot builds the verdict table");
  assert.deepEqual(
    rows[0].querySelectorAll("td").map((cell) => cell.textContent),
    ["ชุดที่ 1", "ผ่าน", "3", "4"],
    "thai verdict labels and columns",
  );
  events.emit("run", { data: JSON.stringify({ run_state: "running" }) });
  assert.equal(status?.textContent, "กำลังตรวจ", "thai run state label");
}

function testFormsJs(): void {
  const document = new MockDocument();
  const form = new HTMLFormElement();
  form.setAttribute("data-confirm", "Post?");
  form.className = "submission-form";
  form.dataset.confirm = "Post?";
  const button = new HTMLButtonElement();
  button.setAttribute("type", "submit");
  button.textContent = "Submit";
  form.appendChild(button);
  document.appendChild(form);
  let confirmAnswer = false;
  const window = {
    confirm: () => confirmAnswer,
    setTimeout: (callback: () => void) => {
      callback();
      return 0;
    },
  };
  runScript("forms.js", document, { window });

  const submitEvent = {
    target: form,
    defaultPrevented: false,
    preventDefault() {
      submitEvent.defaultPrevented = true;
    },
  };
  form.dispatch("submit", submitEvent);
  assert.equal(submitEvent.defaultPrevented, true, "declined confirmation stops submit");

  confirmAnswer = true;
  const allowed = new HTMLFormElement();
  allowed.className = "submission-form";
  const allowedButton = new HTMLButtonElement();
  allowedButton.setAttribute("type", "submit");
  allowedButton.textContent = "Submit";
  allowed.appendChild(allowedButton);
  const idempotency = new HTMLInputElement();
  idempotency.setAttribute("name", "idempotency_key");
  allowed.appendChild(idempotency);
  document.appendChild(allowed);
  document.dispatch("htmx:beforeRequest", { target: allowed });
  assert.equal(allowedButton.getAttribute("aria-disabled"), "true", "busy state marks button");
  assert.equal(allowedButton.disabled, false, "busy state keeps focus on submit button");
  assert.equal(allowedButton.getAttribute("aria-busy"), "true");
  assert.notEqual(idempotency.value, "", "idempotency key is generated");
  const firstKey = idempotency.value;
  document.dispatch("htmx:afterRequest", { target: allowed, detail: { xhr: { status: 500 } } });
  assert.equal(idempotency.value, firstKey, "error keeps the in-flight idempotency key");
  document.dispatch("htmx:afterRequest", { target: allowed, detail: { xhr: { status: 201 } } });
  assert.equal(idempotency.value, "", "success clears the idempotency key for the next attempt");
  assert.equal(allowedButton.getAttribute("aria-disabled"), null, "request completion restores button");
  assert.equal(allowedButton.textContent, "Submit");
  document.dispatch("htmx:beforeRequest", { target: allowed });
  assert.notEqual(idempotency.value, firstKey, "next submission rotates to a new key");
}

function testAuthUnsupported(): void {
  const document = new MockDocument();
  const button = new HTMLButtonElement();
  button.dataset.passkey = "true";
  button.dataset.optionsUrl = "/auth/passkey/options";
  button.dataset.finishUrl = "/auth/passkey";
  const message = new HTMLElement("p");
  message.setAttribute("id", "passkey-error");
  document.appendChild(button);
  document.appendChild(message);
  runScript("auth.js", document, { navigator: { credentials: undefined }, window: {} });
  assert.equal(button.disabled, true, "unsupported browser disables passkey button");
  assert.match(message.textContent, /does not support passkeys/);
}

function testHtmxDrift(): void {
  const bundle = readFileSync(join(publicDir, "htmx.min.js"), "utf8");
  const scripts = ["verdict.js", "forms.js"].map((file) =>
    readFileSync(join(publicDir, file), "utf8"),
  );
  const events = new Set<string>();
  for (const script of scripts) {
    for (const match of script.matchAll(/htmx:[A-Za-z]+/g)) {
      events.add(match[0]);
    }
  }
  assert.ok(events.size > 0, "gateway JS listens to htmx events");
  for (const event of events) {
    assert.ok(bundle.includes(event), `htmx event missing from vendored bundle: ${event}`);
  }
  assert.match(bundle, /2\.0\.4/, "vendored htmx version");
  assert.ok(bundle.includes("shouldSwap") && bundle.includes("isError") && bundle.includes("xhr"));
  assert.match(
    readFileSync(join(publicDir, "htmx.LICENSE.txt"), "utf8"),
    /Zero-Clause BSD/,
  );
}

async function testAuthHappyAndCancel(): Promise<void> {
  const document = new MockDocument();
  const button = new HTMLButtonElement();
  button.dataset.passkey = "true";
  button.dataset.optionsUrl = "/auth/passkey/options?lang=th";
  button.dataset.finishUrl = "/auth/passkey?lang=th";
  button.dataset.next = "/classrooms";
  button.textContent = "Use passkey";
  const message = new HTMLElement("p");
  message.setAttribute("id", "passkey-error");
  document.appendChild(button);
  document.appendChild(message);
  document.activeElement = button;
  const calls: Array<{ url: string; init: Record<string, unknown> }> = [];
  let assigned = "";
  const window = {
    PublicKeyCredential: {},
    location: {
      assign: (url: string) => {
        assigned = url;
      },
    },
  };
  const fetch = async (url: string, init: Record<string, unknown>) => {
    calls.push({ url, init });
    if (url.includes("/options")) {
      return {
        ok: true,
        json: async () => ({ options: { challenge: "dGVzdA", allowCredentials: [] } }),
      };
    }
    return { ok: true, redirected: true, url: "/classrooms?lang=th" };
  };
  const credential = {
    id: "cred",
    rawId: new Uint8Array([1, 2]).buffer,
    type: "public-key",
    response: {
      authenticatorData: new Uint8Array([1]).buffer,
      clientDataJSON: new Uint8Array([2]).buffer,
      signature: new Uint8Array([3]).buffer,
      userHandle: null,
    },
  };
  let getBehaviour: () => Promise<unknown> = async () => credential;
  const navigator = {
    credentials: {
      get: () => getBehaviour(),
    },
  };
  runScript("auth.js", document, { window, fetch, navigator });
  await button.dispatchAsync("click", {});
  assert.equal(calls.length, 2, "options and finish requests sent");
  assert.match(calls[1].url, /next=%2Fclassrooms/, "finish URL preserves next");
  assert.equal(assigned, "/classrooms?lang=th", "success navigates to redirect target");
  assert.equal(button.disabled, false, "button restored after success");
  assert.equal(button.textContent, "Use passkey");

  getBehaviour = async () => null;
  await button.dispatchAsync("click", {});
  assert.equal(message.textContent, "Passkey prompt was cancelled.");

  getBehaviour = async () => {
    const error = new Error("cancelled");
    error.name = "NotAllowedError";
    throw error;
  };
  await button.dispatchAsync("click", {});
  assert.equal(message.textContent, "Passkey prompt was cancelled.");
  assert.equal(button.disabled, false);
}

await testVerdictJs();
await testVerdictLocalization();
testFormsJs();
testAuthUnsupported();
await testAuthHappyAndCancel();
testHtmxDrift();
console.log("gateway js behavior assertions passed");
