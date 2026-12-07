/* One file, one live preview. The catalogue holds the decisions; this file draws the current
 * dimension as a strip of choices over a real page, so the preview is the product and there is
 * nothing else to navigate.
 *
 * The page has one address. It reads /current to learn which decision is on screen, so advancing the
 * review is a one-number edit and no query string ever appears. If /current cannot be read it falls
 * back to the first undecided dimension.
 */
const C = window.DESIGN_CATALOGUE;
const STORE_KEY = "cms-learn-design-review-v1";
const DIMS = C.layers.flatMap((layer) =>
  layer.dimensions.map((d) => ({ ...d, layerTitle: layer.title }))
);

let answers = {};
try { answers = JSON.parse(localStorage.getItem(STORE_KEY) || "{}") || {}; } catch (_) { answers = {}; }

const answerFor = (id) => {
  const a = answers[id] || (answers[id] = { sel: [], own: "" });
  if (!Array.isArray(a.sel)) a.sel = [];
  return a;
};
/* The recorded choice for a dimension, readable outside a renderer. */
const answerPick = (id) => (answers[id] && answers[id].sel && answers[id].sel[0]) || "";
const isDecided = (d) => {
  const a = answers[d.id];
  return !!a && (a.sel.length > 0 || (a.own || "").trim() !== "");
};
const save = () => localStorage.setItem(STORE_KEY, JSON.stringify(answers));

/* The server publishes which decision is current, so the page has one address and no query
 * string: open the root and it shows the decision the conversation is on. */
let position = 1;
let CURRENT_DIM = "";

/* The shipped page, rendered at one energy level. Everything below the strip is the product:
 * dark judge-mono ground, the real statement, the editor, the verdict. */
const ENERGY = { "very-calm": 0, calm: 1, balanced: 2, charged: 3, high: 4 };
const TODAY_ENERGY = 1;

/* Register is most visible where the product has bad news to deliver, so the technicality
 * decision previews the page in its compile-error state. */
const REGISTER = {
  tool: {
    run: "Run", submit: "Submit",
    verdict: "Compile failed",
    detail: "Line 12.",
    hint: "main.cpp:12:5: error: expected ';' before '}'",
  },
  "mostly-tool": {
    run: "Run tests", submit: "Submit",
    verdict: "Compile failed",
    detail: "Line 12: expected ';' before '}'.",
    hint: "What does this mean?",
  },
  neutral: {
    run: "Run tests", submit: "Submit",
    verdict: "Could not compile",
    detail: "Something in your program stopped the compiler on line 12.",
    hint: "Check line 12.",
  },
  "mostly-human": {
    run: "Run tests", submit: "Submit",
    verdict: "Could not compile",
    detail: "Your program didn't compile: line 12 needs a semicolon before the closing brace.",
    hint: "",
  },
  "plain-plus-verbatim": {
    run: "Run tests", submit: "Submit",
    verdict: "Compile error",
    detail: "Line 12: a semicolon is missing before the closing brace.",
    hint: "main.cpp:12:5: error: expected ';' before '}' token",
  },
  human: {
    run: "Check it", submit: "Submit",
    verdict: "Almost there",
    detail: "The compiler stopped at line 12 — a semicolon is missing before the closing brace. Fix that and submit again.",
    hint: "",
  },
};

/* Ten errors, in the same five voices: the message has to survive a compile that is long, not
 * just a one-line typo. Nothing here decides truncation — the judge already emits all of them. */
const MULTI = {
  tool: {
    head: "Compile failed. 10 errors.",
    lines: ["Line 12.", "Line 18.", "Line 40."],
  },
  "mostly-tool": {
    head: "Compile failed. 10 errors.",
    lines: [
      "Line 12: expected ';' before '}'.",
      "Line 18: 'n' was not declared in this scope.",
      "Line 40: no matching function for call to 'bfs'.",
    ],
  },
  neutral: {
    head: "Could not compile. 10 things went wrong.",
    lines: [
      "Line 12 stopped the compiler.",
      "Line 18 uses a name that is not declared.",
      "Line 40 calls something that does not exist.",
    ],
  },
  "mostly-human": {
    head: "Your program didn't compile. 10 things need fixing.",
    lines: [
      "Line 12 is missing a semicolon.",
      "Line 18 uses n before it exists.",
      "Line 40 calls bfs with the wrong arguments.",
    ],
  },
  "plain-plus-verbatim": {
    head: "Compile error: a semicolon is missing before the closing brace.",
    lines: [
      "main.cpp:12:5: error: expected ';' before '}' token",
      "main.cpp:18:3: error: 'n' was not declared in this scope",
      "main.cpp:40:9: error: no matching function for call to 'bfs(int, int)'",
    ],
  },
  human: {
    head: "Almost there — 10 errors, and the first one is the real blocker.",
    lines: [
      "Line 12 is missing a semicolon before the closing brace.",
      "Line 18 only fails because of that one.",
      "Start with 12; several of the others will disappear with it.",
    ],
  },
};

/* The same voice on good news: a register that only works when delivering a failure is half a voice. */
const SUCCESS = {
  tool: { head: "Accepted", detail: "" },
  "mostly-tool": { head: "Accepted", detail: "10 / 10 tests · 0.04 s" },
  neutral: { head: "All tests passed", detail: "10 / 10 · 0.04 s · 12 MB" },
  "mostly-human": { head: "All tests passed", detail: "Your solution passed 10 of 10 tests." },
  "plain-plus-verbatim": { head: "Accepted", detail: "10 / 10 tests · 0.04 s" },
  human: { head: "That's it — all 10 tests pass", detail: "0.04 s, 12 MB. Next up: Range Sum Queries." },
};

function casesFor(reg, energy) {
  const r = REGISTER[reg];
  const ok = SUCCESS[reg];
  return `<div class="cases">
    <div class="case"><div class="case-h">One error</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-verdict bad"><b>${r.verdict}</b><span>${r.detail}</span></div>${r.hint ? `<div class="pp-hint">${r.hint}</div>` : ""}</div></div>
    <div class="case"><div class="case-h">Ten errors</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-verdict bad"><b>${MULTI[reg].head}</b></div><div class="pp-errlist">${MULTI[reg].lines.map((l) => `<div>${l}</div>`).join("")}</div><div class="pp-hint">First 3 of 10 · full log (12 KB)</div></div></div>
    <div class="case"><div class="case-h">All tests pass</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-verdict"><b>${ok.head}</b>${ok.detail ? `<span>${ok.detail}</span>` : ""}</div></div></div>
  </div>`;
}

/* Voice is the personality across labels, empty states and verdicts, where register is only the
 * technical-to-human axis. Same page, different speaker. */
const VOICE = {
  operator: { run: "Run", submit: "Submit", ok: "Accepted", bad: "Wrong answer. Test 24 of 30.", empty: "No tasks match." },
  coach: { run: "Run tests", submit: "Submit", ok: "Nice — all 10 tests passed.", bad: "Almost — test 24 is the one that failed. Check the empty grid case.", empty: "Nothing here yet. Try a wider range — you're close." },
  teacher: { run: "Run tests", submit: "Submit", ok: "Your solution passed 10 of 10 tests.", bad: "Your solution passed 8 of 10 tests.", empty: "No tasks match these filters." },
  peer: { run: "Run tests", submit: "Submit", ok: "All green. That one's done.", bad: "Test 24 says no. BFS again?", empty: "No matches. Loosen it a bit?" },
  neutral: { run: "Run tests", submit: "Submit", ok: "All tests passed.", bad: "Wrong answer on test 24.", empty: "No tasks match these filters." },
  "formal-th": { run: "ตรวจสอบ", submit: "ส่งคำตอบ", ok: "ผลการตรวจ: ผ่านทั้ง 10 กรณีทดสอบ", bad: "ผลการตรวจ: ไม่ผ่านกรณีทดสอบที่ 24", empty: "ไม่พบโจทย์ที่ตรงกับเงื่อนไข" },
  playful: { run: "Run it", submit: "Send it", ok: "Nailed it — 10/10 ✨", bad: "Oof, test 24 got you. One more go?", empty: "Nothing here! Fewer filters?" },
  "bilingual-mirror": { run: "ตรวจสอบ / Run", submit: "ส่งคำตอบ / Submit", ok: "ผ่านทั้งหมด 10/10 · All 10 tests passed", bad: "ไม่ผ่านกรณีที่ 24 · Wrong answer on test 24", empty: "ไม่พบโจทย์ · No tasks match" },
};

function voiceCases(id, energy) {
  const v = VOICE[id];
  return `<div class="cases">
    <div class="case"><div class="case-h">Nothing found</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-empty">${v.empty}</div></div></div>
    <div class="case"><div class="case-h">Wrong answer</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-verdict bad"><b>${v.bad}</b></div></div></div>
    <div class="case"><div class="case-h">All tests pass</div>
      <div class="pp mini" data-lv="${energy}"><div class="pp-verdict"><b>${v.ok}</b></div></div></div>
  </div>`;
}

/* A statement long enough that the line breaks are the thing under review, rather
 * than a paragraph that fits on two lines whatever the column is. */
const STATEMENT = "You are given a grid of <code>n</code> rows and <code>m</code> columns. Each cell is either free or blocked. Starting at the top-left cell you may move up, down, left or right into a free cell, and each move costs one step. Print the minimum number of steps needed to reach the bottom-right cell, or <code>-1</code> if no such route exists. The grid may be as large as 2000 by 2000 cells, so any solution that explores the same cell twice will exceed the time limit.";

const OPTION = new Map();
C.layers.forEach((l) => l.dimensions.forEach((d) => d.options.forEach((o) => OPTION.set(`${d.id}:${o.id}`, o))));

/* A theme policy is about how many grounds exist, so the three possible grounds are shown. */
/* Each policy is a statement about how many grounds exist and which one wins, so each draws that
 * statement and nothing else. Drawing all three grounds for every option made six policies render the
 * same page, which is not a preview of a decision. */
function themeCases(optId) {
  const ground = (bg, ink, label, note) => `<div class="case"><div class="case-h">${label}</div>
    <div class="pp mini" style="background:${bg};color:${ink}">
      <div class="pp-verdict"><b>✓ Accepted</b><span>10 / 10 tests</span></div>
    </div>${note ? `<div class="case-n">${note}</div>` : ""}</div>`;
  const DARK = ground("#141210", "#ece5da", "Dark (chosen ground)");
  const LIGHT = ground("#f7f8f3", "#161a12", "Light (recorded light set)");
  const CONTRAST = ground("#ffffff", "#000000", "High contrast, no mid-tones");
  const SWITCH = `<div class="case-n"><span class="theme-sw">● Dark</span> / Light — one control, remembered per account</div>`;
  const CASES = {
    dark: [DARK, "One ground, and no control to leave it."],
    light: [LIGHT, "One ground, and no control to leave it."],
    os: [DARK + LIGHT, "The reader's OS decides; nothing is stored."],
    toggle: [DARK + LIGHT + SWITCH, "The OS decides until the reader overrides, then the choice is remembered."],
    "toggle-only": [DARK + SWITCH, "A visible switch, dark by default, no OS following."],
    "per-page": [ground("#f7f8f3", "#161a12", "Statement — light"), ground("#141210", "#ece5da", "Editor and verdict — dark"), "Two grounds on one page, split by role."],
    "hc-mode": [DARK + LIGHT + CONTRAST, "A third theme with no mid-tones, for readers who need it."],
  };
  const entry = CASES[optId];
  if (!entry) return "";
  const [panels, note] = entry;
  return `<div class="cases">${panels}</div><div class="case-note">${note}</div>`;
}

function levelFor(dimId) {
  const chosen = (answers[dimId] && answers[dimId].sel[0]) || "";
  return ENERGY[chosen] ?? TODAY_ENERGY;
}

/* What a choice would write into the token file. The strip says it under the chips, so an option's
 * consequence is visible beside the option itself instead of being inferred from the preview. */
const TOKEN_EFFECT = {
  ground: (d) => d && [`--bg: ${d.bg}`, `--text: ${d.ink}`, `--muted: ${d.muted}`, `--border: ${d.line}`],
  accent: (d) => d && [`--accent: ${d.bg}`, `--accent-ink: ${d.on}`],
  "muted-tone": (d) => d && [`--muted: ${d.muted}`],
  radius: (_d, id) =>
    id === "mixed"
      ? ["--radius-table: 0px", "--radius-well: 2px", "--radius-card: 4px", "--radius-badge: 999px"]
      : id === "pill"
        ? ["--radius-field: 999px", "--radius-box: 2px"]
        : [`--radius: ${id}px`],
  elevation: (d) => d && [`--border-w: ${d.border}px`],
  "surface-ramp": (d) => d && [
    ["--surface", d.surface], ["--surface-2", d.surface2], ["--surface-3", d.surface3],
    ["--border-strong", d.borderStrong], ["--faint", d.faint],
  ].filter(([, v]) => v).map(([k, v]) => `${k}: ${v}`),
  "status-hues": (d) => d && d.colors && ["--ok", "--warn", "--bad", "--info"].map((k, i) => `${k}: ${d.colors[i]}`),
  "code-family": (d) => d && [`--font-mono: ${d.stack}`],
  spacing: (_d, id) => [1, 2, 3, 4, 6, 8].map((n, i) => `--s-${i + 1}: ${n * Number(id)}px`),
  "base-size": (_d, id) => [`--font-size: ${id}px`],
};

/* The reason an option wins or loses belongs beside the option, not in a tooltip: the record's third
 * rule is that every option is proposed with its design-theory reason. The line shows the chosen one and
 * falls back to the pointer's. */
function whyLine(dim, optId) {
  const picked = optId || "";
  const o = picked ? OPTION.get(`${dim.id}:${picked}`) : undefined;
  if (!o) return "";
  return `<div class="strip-why"><span>why</span> ${esc(o.theory)}${o.flag ? ` <b class="strip-flag">reopens: ${esc(o.flag)}</b>` : ""}</div>`;
}

function tokenEffect(dim, optId) {
  const f = TOKEN_EFFECT[dim.id];
  if (!optId) return "";
  const out = f ? f(demoFor(dim.id, optId), optId) : null;
  if (!out || !out.length) return `<div class="strip-effect"><span>writes</span> <code>no token — this choice changes markup only</code></div>`;
  return `<div class="strip-effect"><span>writes</span> ${out.map((v) => `<code>${esc(v)}</code>`).join(" ")}</div>`;
}

function demoFor(dimId, optId) {
  const o = OPTION.get(`${dimId}:${optId}`);
  return o ? o.demo : undefined;
}

const CONTRAST_MUTE = { aa: "62%", aaa: "80%", "aa-body": "72%", max: "92%" };

/* The theme decision says how many grounds exist and which one wins: `os` follows the reader, a
 * fixed answer picks one. The light values are the recorded light set, so the page shows what the
 * record says rather than a scheme invented here. */
function preferredScheme() {
  const t = answerPick("theme");
  if (t === "light") return "light";
  if (t === "dark") return "dark";
  return window.matchMedia && window.matchMedia("(prefers-color-scheme: light)").matches ? "light" : "dark";
}

/* The recorded light face: ground, ink, accent and the four judgement hues that clear 7:1 on it. */
function lightFace() {
  /* demoFor returns the demo itself, not the option, so the light face is on it directly. */
  const d = demoFor("light-set", answerPick("light-set"));
  const light = d && d.light;
  return light ? { ground: { bg: light.bg, ink: light.ink }, accent: { bg: light.acc, on: light.inkOn }, status: light.status } : null;
}

function cssFor(ground, accent, status, mute) {
  const parts = [];
  if (ground) parts.push(`background-color:${ground.bg}`, `color:${ground.ink}`);
  if (accent) parts.push(`--acc:${accent.bg}`, `--acc-ink:${accent.on}`);
  if (status && status.length === 4) {
    parts.push(`--ok:${status[0]}`, `--warn:${status[1]}`, `--bad:${status[2]}`, `--info:${status[3]}`);
  }
  if (mute) parts.push(`--mute:${mute}`);
  return parts.length ? ` style="${parts.join(";")}"` : "";
}

/* The status palette is four colours that only matter together, so they are shown together. */
function statusCases(colors, glyph) {
  const [ok, warn, bad, info] = colors || ["var(--ok)", "var(--warn)", "var(--bad)", "var(--info)"];
  const g = (mark) => (glyph ? `${mark} ` : "");
  const vars = `--ok:${ok};--warn:${warn};--bad:${bad};--info:${info}`;
  return `<div class="cases four">
    <div class="case"><div class="case-h">Accepted</div>
      <div class="pp mini" style="${vars}"><div class="pp-verdict"><b>${g("✓")}Accepted</b><span>10 / 10 tests</span></div></div></div>
    <div class="case"><div class="case-h">Warning</div>
      <div class="pp mini" style="${vars}"><div class="pp-verdict warn"><b>${g("!")}Memory close to the limit</b><span>241 / 256 MB</span></div></div></div>
    <div class="case"><div class="case-h">Wrong answer</div>
      <div class="pp mini" style="${vars}"><div class="pp-verdict bad"><b>${g("✕")}Wrong answer</b><span>test 24 of 30</span></div></div></div>
    <div class="case"><div class="case-h">Information</div>
      <div class="pp mini" style="${vars}"><div class="pp-verdict info"><b>${g("i")}Queued</b><span>position 3</span></div></div></div>
  </div>`;
}

function taskPage(opts = {}) {
  const pick = (id) => (answers[id] && answers[id].sel[0]) || "";
  const energy = opts.energy ?? levelFor("energy");
  const reg = opts.register ? REGISTER[opts.register] : null;
  const voiceId = opts.voice || pick("voice");
  const v = voiceId ? VOICE[voiceId] : null;
  const verdictMark = opts.glyph ? "✓ " : "";
  const runLabel = reg ? reg.run : v ? v.run : "Run tests";
  const submitLabel = reg ? reg.submit : v ? v.submit : "Submit";
  const eraId = opts.era || pick("era");
  const groundId = opts.groundId !== undefined ? opts.groundId : pick("ground");
  /* A scheme-specific answer wins over the dark defaults, so the page under review is the face the
   * reader is actually in. */
  const face = opts.face !== undefined ? opts.face : (preferredScheme() === "light" ? lightFace() : null);
  const g = opts.ground !== undefined ? opts.ground : (face ? face.ground : demoFor("ground", groundId || "olive"));
  const acc = opts.accent !== undefined ? opts.accent : (face ? face.accent : demoFor("accent", pick("accent")));
  const statusId = opts.statusId !== undefined ? opts.statusId : pick("status");
  const statusRaw = opts.status !== undefined ? opts.status : demoFor("status", statusId);
  const statusDemo = face && face.status ? face.status : statusRaw && statusRaw.colors ? statusRaw.colors : statusRaw;
  const logo = opts.logo || pick("logo") || "mark-word";
  const brandId = opts.brandId !== undefined ? opts.brandId : pick("brand-colours") || pick("accent-count");
  const brandAttr = brandId ? ` data-brand="${brandId}"` : "";
  const contrastId = opts.contrastId !== undefined ? opts.contrastId : pick("contrast");
  const style = cssFor(g, acc, statusDemo, CONTRAST_MUTE[contrastId]);
  const groundAttr = groundId ? ` data-ground="${groundId}"` : "";
  const era = eraId ? ` data-era="${eraId}"` : "";
  const brand = logo === "none" ? ""
    : logo === "mark" ? `<span class="pp-mark pp-mark-lg" role="img" aria-label="CMS Learn"></span>`
    : logo === "word" ? `<b>CMS Learn</b>`
    : `<span class="pp-mark" aria-hidden="true"></span><b>CMS Learn</b>`;
  const hero = logo === "hero" ? `<div class="pp-hero"><span class="pp-mark" aria-hidden="true"></span></div>` : "";
  const th = opts.lang === "th" || opts.lang === "th+en";
  const both = opts.lang === "th+en";
  const title = th ? "เส้นทางสั้นที่สุดในตาราง" : "Shortest Path in a Grid";
  const sub = th ? "" : `<div class="pp-th" lang="th">เส้นทางสั้นที่สุดในตาราง</div>`;
  const para = opts.paragraph
    ? `<p class="pp-p">${opts.paragraph}</p>`
    : th
    ? `<p class="pp-p" lang="th">กำหนดตารางขนาด <code>n</code> แถว <code>m</code> คอลัมน์ แต่ละช่องเป็นช่องว่างหรือช่องกีดขวาง จงหาจำนวนก้าวที่น้อยที่สุด หรือ <code>-1</code> ถ้าไปไม่ถึง</p>${both ? `<p class="pp-p">You are given a grid of <code>n</code> rows and <code>m</code> columns. Print the minimum number of steps, or <code>-1</code>.</p>` : ""}`
    : `<p class="pp-p">You are given a grid of <code>n</code> rows and <code>m</code> columns. Each cell is either free or blocked. Print the minimum number of steps, or <code>-1</code>.</p>`;
  const extra = opts.extraClass ? `${opts.extraClass} ` : "";
  const fonts = opts.fonts || fontsFromRecord();
  const pairAttr = ' data-pair="fonts"';
  const scaleAttr = ' data-scale="sizes"';
  const measureAttr = ' data-measure="width"';
  const numAttr = opts.num ? ' data-num="digits"' : "";
  const codeAttr = opts.codeStyle ? ` data-code="${opts.codeStyle}"` : "";
  const gridAttr = opts.grid ? ` data-grid="${opts.grid}"` : "";
  const densityAttr = opts.density ? ` data-density="${opts.density}"` : "";
  const spaceAttr = opts.space ? ' data-space="unit"' : "";
  const radiusAttr = opts.radius ? ` data-radius="${opts.radius}"` : "";
  const printAttr = opts.printMode ? ` data-print="${opts.printMode}"` : "";
  const elevAttr = opts.elev ? ` data-elev="${opts.elev}"` : "";
  const texAttr = opts.tex ? ` data-tex="${opts.tex}"` : "";
  const btnAttr = opts.btn ? ` data-btn="${opts.btn}"` : "";
  const ioAttr = opts.io ? ` data-io="${opts.io}"` : "";
  const limAttr = opts.lim ? ` data-lim="${opts.lim}"` : "";
  const edAttr = opts.ed ? ` data-ed="${opts.ed}"` : "";
  const smAttr = opts.sm ? ` data-sm="${opts.sm}"` : "";
  const bfAttr = opts.bf ? ` data-bf="${opts.bf}"` : "";
  const mlAttr = opts.ml ? ` data-ml="${opts.ml}"` : "";
  const mtAttr = opts.mt ? ` data-mt="${opts.mt}"` : "";
  const foAttr = opts.fo ? ` data-fo="${opts.fo}"` : "";
  const fontVars = ["ui", "prose", "code", "title", "thai"].filter((k) => fonts[k]).map((k) => `--f-${k}:${fonts[k]}`).join(";");
  const scaleSource = opts.scale || recordedScale(Number((answers["base-size"] && answers["base-size"].sel[0]) || 14) || 14);
  const scaleVars = Object.entries(scaleSource).map(([k, v]) => `--${k}:${v}`).join(";");
  const measureVars = `--measure:${opts.measure || recordedMeasure()}`;
  const numVars = opts.num ? `--num:${opts.num}` : "";
  const spaceVars = opts.space ? `--sp-gap:${opts.space.gap};--sp-pad:${opts.space.pad}` : "";
  const radiusVars = opts.radius ? `--rad:${opts.radius === "pill" || opts.radius === "mixed" ? "2px" : `${opts.radius}px`};--rad-panel:${opts.radius === "mixed" ? "4px" : "2px"}` : "";
  /* The stylesheet holds no palette of its own, so the page needs the recorded ground, ink and body
   * size as variables. They come from the record, never from a default in the CSS. */
  const baseSize = (answers["base-size"] && answers["base-size"].sel[0]) || "16";
  const baseVars = `--pp-bg:${answers.ground && answers.ground.sel[0] === "warm-dark" ? "#141210" : (opts.bg || "#141210")};--pp-base:${baseSize}px`;
  const extraVars = [fontVars, scaleVars, measureVars, numVars, spaceVars, radiusVars, baseVars].filter(Boolean).join(";");
  const styleWithFonts = extraVars
    ? (style ? style.replace(/ style="(.*)"$/, ` style="$1;${extraVars}"`) : ` style="${extraVars}"`)
    : style;
  return `<div class="${extra}pp"${era}${groundAttr}${brandAttr}${pairAttr}${scaleAttr}${measureAttr}${numAttr}${codeAttr}${gridAttr}${densityAttr}${spaceAttr}${radiusAttr}${printAttr}${elevAttr}${texAttr}${btnAttr}${ioAttr}${limAttr}${edAttr}${smAttr}${bfAttr}${mlAttr}${mtAttr}${foAttr}${styleWithFonts} data-lv="${energy}">
    <div class="pp-top">
      ${brand}
      <span class="pp-lang">ไทย / EN</span>
    </div>
    <div class="pp-body">
      ${hero}
      <div class="pp-crumb">TOI-Zero › Stage 2</div>
      <h1 class="pp-title">${title}</h1>
      ${sub}
      ${brandId === "track" ? `<div class="pp-tracks"><span class="pp-track usaco">USACO · gold</span><span class="pp-track ioi">IOI · day 2</span></div>` : ""}
      <div class="pp-meta"><span class="pp-diff">1200</span><span class="pp-topic">bfs</span><span class="pp-topic">queue</span><span class="pp-lim">1 s · 256 MB</span></div>
      ${para}
      <div class="pp-io"><pre>${th ? "ข้อมูลเข้า" : "Input"}
3 4
....
.#..
....</pre><pre>${th ? "ผลลัพธ์" : "Output"}
5</pre></div>
      <div class="pp-ed">
        <div class="pp-edbar"><span>main.cpp</span><span class="pp-run">${runLabel}</span><span class="pp-submit">${submitLabel}</span></div>
        <pre class="pp-code">int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  // bfs from (sr, sc)
}</pre>
      </div>
      ${energy >= 2 ? `<div class="pp-prog"><i></i></div>` : ""}
      ${reg
        ? `<div class="pp-verdict bad"><b>${reg.verdict}</b><span>${reg.detail}</span></div>${reg.hint ? `<div class="pp-hint">${reg.hint}</div>` : ""}`
        : `<div class="pp-verdict"><b>${verdictMark}${v ? v.ok : "Accepted"}</b><span>10 / 10 tests · 0.04 s · 12 MB</span></div>`}
      ${energy >= 3 ? `<div class="pp-strip">${energy >= 4 ? '<span class="pp-stars">★★★</span>' : ""}Stage complete · 3 tasks today</div>` : ""}
      ${opts.extraBody || ""}
    </div>
  </div>`;
}

/* The faces each decision has already fixed, in one place: a later preview has to
 * stand on the recorded product, not on the shipped one. */
const CODE_FACE = "'Arundina Sans Mono', monospace";
const LATIN_STACK = {
  arundina: "'Arundina Sans Mono', monospace",
  jetbrains: "'JetBrains Mono', 'Noto Sans Thai', monospace",
  "plex-mono": "'IBM Plex Mono', 'Noto Sans Thai', monospace",
  commit: "'Commit Mono', 'Noto Sans Thai', monospace",
  inter: "'Inter'",
  "plex-sans": "'IBM Plex Sans'",
  "source-sans": "'Source Sans 3'",
  atkinson: "'Atkinson Hyperlegible'",
  system: "system-ui",
};
const THAI_STACK = {
  arundina: "'Arundina Sans Mono', monospace",
  noto: "'Noto Sans Thai'",
  "plex-thai": "'IBM Plex Sans Thai'",
  "plex-loop": "'IBM Plex Sans Thai Looped'",
  sarabun: "'Sarabun'",
  prompt: "'Prompt'",
  trirong: "'Trirong'",
  native: "system-ui",
};
const DISPLAY_STACK = {
  serif: { title: "'Trirong', serif", thai: "'Trirong', serif" },
  mono: { title: "'Arundina Sans Mono', monospace", thai: "'Arundina Sans Mono', monospace" },
  condensed: { title: "'Archivo Narrow', sans-serif", thai: "'Prompt', sans-serif" },
  "no-third": { title: "'Inter', sans-serif", thai: "'Prompt', sans-serif" },
};

/* A renderer that is not about type still has to sit on the record: the text and
 * display faces are fixed, the code face waits for its own decision. */
function fontsFromRecord() {
  const pick = (id) => (answers[id] && answers[id].sel[0]) || "";
  const latin = LATIN_STACK[pick("latin-face")] || "'Arundina Sans Mono', monospace";
  const thai = THAI_STACK[pick("thai-face")] || "";
  const display = DISPLAY_STACK[pick("display-face")] || null;
  const prose = thai ? `${latin}, ${thai}, sans-serif` : `${latin}, sans-serif`;
  return {
    ui: prose,
    prose,
    code: CODE_FACE,
    title: display ? display.title : prose,
    thai: display && thai === "" ? display.thai : (thai || prose),
  };
}

/* The size ratio and the base size are two decisions, so a preview asks the record
 * for whichever one it is not deciding. */
const RATIO_STEPS = { "1.125": 1.125, "1.2": 1.2, "1.25": 1.25, "1.333": 1.333, "1.414": 1.414, "1.5": 1.5, "1.618": 1.618 };
function ratioScale(ratio, basePx = 16) {
  return {
    "s-1": `${+(basePx / ratio).toFixed(1)}px`,
    s0: `${basePx}px`,
    s1: `${+(basePx * ratio).toFixed(1)}px`,
    s3: `${+(basePx * ratio ** 3).toFixed(1)}px`,
  };
}
function recordedScale(basePx) {
  const ratio = RATIO_STEPS[(answers.scale && answers.scale.sel[0]) || ""] || 1.25;
  return {
    "s-1": `${+(basePx / ratio).toFixed(1)}px`,
    s0: `${basePx}px`,
    s1: `${+(basePx * ratio).toFixed(1)}px`,
    s3: `${+(basePx * ratio ** 3).toFixed(1)}px`,
  };
}

/* Both hierarchy dimensions are combinations of the same five channels, so one
 * renderer serves them; a channel that is off stops carrying weight of its own. */
function channels(dimId, optId) {
  const d = demoFor(dimId, optId);
  if (!d) return taskPage({ energy: levelFor("energy") });
  const on = ["size", "weight", "color", "spacing", "rule"].filter((k) => d[k]);
  return taskPage({ energy: levelFor("energy"), extraClass: ["hier", ...on.map((k) => `h-${k}`)].join(" ") });
}

/* The prose cap is a recorded decision too, so a page that is not deciding it has
 * to carry it: full width means no cap at all. */
function recordedMeasure() {
  const chosen = (answers.measure && answers.measure.sel[0]) || "";
  const option = demoFor("measure", chosen);
  if (!option) return "68ch";
  return option.ch >= 110 ? "none" : `${option.ch}ch`;
}

/* The shell is the frame every page sits in, so a later decision about the column
 * is judged inside the frame the record already chose. */
const SHELL_TYPES = { top: "top", "top-side": "top-side", "top-rail": "top-rail", "icon-rail": "icon-rail", dual: "dual", centered: "centered", full: "full", split: "split" };

function shellFrame(type, extraVars, page = taskPage({ energy: levelFor("energy") }), barHtml, afterBar) {
  const withNav = type === "top" || type === "centered" || type === "full";
  const bar = barHtml || `<div class="sh-bar"><b>CMS Learn</b>${withNav ? "<span>Curriculum</span><span>Tasks</span><span>Progress</span>" : ""}<span class="sh-spacer"></span><span>ไทย / EN</span><span>Sign in</span></div>`;
  const side = `<aside class="sh-side"><b>Stage</b><span>1 · Basics</span><span>2 · Graphs</span><span>3 · Dynamic programming</span><span>4 · Geometry</span></aside>`;
  const rail = `<aside class="sh-rail"><b>On this page</b><span>Statement</span><span>Limits</span><span>Submit</span><b>Limits</b><span class="pp-lim">1 s · 256 MB</span></aside>`;
  const icons = `<aside class="sh-icons"><span>▤</span><span>◫</span><span>⌸</span><span>⌂</span></aside>`;
  const main = `<main class="sh-main">${page}</main>`;
  const body = {
    top: main,
    "top-side": side + main,
    "top-rail": main + rail,
    "icon-rail": icons + main,
    dual: icons + side + main,
    centered: main,
    full: main,
    split: `<div class="sh-main">${page}</div><div class="sh-pane-right"><div class="sh-pane-h">Editor</div></div>`,
  }[type];
  const style = extraVars ? ` style="${extraVars}"` : "";
  const inner = type === "centered"
    ? `<div class="sh-centered"><div class="sh-card"><div class="sh-body">${body}</div></div></div>`
    : `<div class="sh-body">${body}</div>`;
  return `<div class="sh sh-${type}"${style}>${bar}${afterBar || ""}${inner}</div>`;
}

/* The tasks page with the recorded treatments: a topic filter, the get-a-task
 * block the caller supplies, and the table the record chose for the bank. */
/* The topic chooser replaces the topic column, because the column and the chooser were both
 * showing the same topics: the left column listed them and the main area drew them again. */
const TOKEN_UI = {
  "token-tokens-above": (label) => recordedTopicColumn(""),
};



/* A control drawn where it is used: inside the topic column, above the get-a-task block, with the
 * result list left where the record puts it. A preview that rebuilt the main area instead drew a
 * second topic list beside the chooser's own, which is the fault this helper removes. */
function controlColumn(controlHtml, actsHtml) {
  return tasksPage(actsHtml, controlHtml);
}

/* The recorded topic column, drawn in one place: a search field holding the chosen topics as tokens,
 * and a dropdown that opens under it with a few fuzzy matches, each one row. Enter or a click adds the
 * row to the tokens above; the dropdown closes on add, and is never a list standing open. */
function recordedTopicColumn(actsHtml) {
  const rows = [["bfs", true], ["graphs", true], ["dynamic programming", false], ["geometry", false], ["strings", false]];
  const tokens = rows.filter(([, on]) => on).map(([t]) => `<span class="tk-t">${t}<span class="tk-x" role="button">×</span></span>`).join("");
  const matches = rows.filter(([, on]) => !on).slice(0, 3)
    .map(([t], i) => `<div class="tk-opt${i === 0 ? " on" : ""}" role="option">${t}</div>`).join("");
  return `<span class="tl-h">Topics</span>
    <div class="tk-field">
      <div class="tk-bar">${tokens}<input class="tk-i" data-probe="type" placeholder="Filter topics" readonly></div>
      <div class="tk-drop" data-probe="topic-dropdown" role="listbox">${matches}</div>
    </div>${actsHtml}`;
}

function tasksPage(actsHtml, chooserHtml, resultBody) {
  const rows = [["Shortest Path in a Grid", "1200", "bfs", "solved"], ["Range Sum Queries", "1400", "graphs", "open"], ["Bracket Matching", "900", "strings", "open"], ["Area of a Polygon", "1600", "geometry", "locked"]];
  /* The list is what the chooser leaves: two topics chosen, so the rows carry one of them. */
  const shown = rows.filter((r) => r[2] === "bfs" || r[2] === "graphs");
  /* The column the record settled, whether or not this preview supplies a control of its own: a page
     * with no filter is not the page the record describes. */
  const side = `<aside class="tl-side tl-side-tk">${chooserHtml || recordedTopicColumn(actsHtml)}</aside>`;
  const counts = `<p class="tl-count">${shown.length} tasks match the chosen topics</p>`;
  const table = resultBody || counts + `<div class="tl-table"><div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>` +
    shown.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join("") + `</div>`;
  return `<div class="pp"><div class="tl">${side}<main class="tl-main"><h1 class="hm-h">Tasks</h1>${table}</main></div></div>`;
}


/* Each decision knows how to apply one of its options to the preview, keyed by the decision id.
 * A decision with no entry shows today's page, and the strip says so rather than pretending. */
/* One run drawn three ways: a run of nodes for a few tests, a strip grouped by subtask for many, and
 * the same strip stacked for a narrow pane. The motion is the step the record is about. */
function timelineRun(count = 4) {
  const CASE = [["1", "AC"], ["2", "WA"], ["3", "TLE"], ["4", "AC"], ["5", "AC"], ["6", "AC"]].slice(0, count);
  return `<div class="vd-time" data-motion="step">${CASE.map(([i, v]) => `<span class="vd-node vd-${v.toLowerCase()}" title="${v}">${i}</span>`).join("")}</div>`;
}

function timelineStrip() {
  const GROUPS = [["Subtask 1 · 20 tests", 20, 3], ["Subtask 2 · 40 tests", 40, 0], ["Subtask 3 · 40 tests", 40, 0]];
  const state = (n, failAt) => (failAt ? (i) => (i === failAt ? "wa" : "ac") : () => "ac");
  return `<div class="vd-ts">
    ${GROUPS.map(([label, n, failAt], g) => {
      const pick = state(n, failAt || (g === 0 ? 3 : 0));
      const cells = Array.from({ length: n }, (_, i) => `<i class="vd-tc vd-${pick(i)}"></i>`).join("");
      return `<div class="vd-tg"><div class="vd-tgh"><span>${label}</span><b>${g === 0 ? "1 failed" : "passed"}</b></div><div class="vd-tcells">${cells}</div></div>`;
    }).join("")}
  </div>`;
}

/* Worked examples on the statement pane: the tabs hold the count, the pair holds the comparison, and
 * the note is passed in so the layout and the note rule are drawn from one page. */
function samplePage(layout, note = "The grid has 3 rows and 4 columns. Five moves reach the end, so the answer is 5.") {
  const IN = "3 4\n....\n.#..\n....";
  const OUT = "5";
  const box = (label, text) => `<div class="smp-box"><div class="smp-h"><span>${label}</span><button type="button" class="smp-copy" data-probe="copy">copy</button></div><pre>${text}</pre></div>`;
  const pair = (cls = "smp-side") => `<div class="smp ${cls}">${box("Input", IN)}${box("Output", OUT)}</div>`;
  const tabs = (inner) => `<div class="smp smp-tabs"><div class="smp-tbar"><span class="on">Example 1</span><span>Example 2</span><span>Example 3</span></div>${inner}</div>`;
  const noteHtml = note ? `<p class="smp-note">${note}</p>` : "";
  const SAMPLE = {
    side: pair(),
    stacked: `<div class="smp smp-stack">${box("Input", IN)}${box("Output", OUT)}</div>`,
    "tabs-side-by-side-note": `${tabs(pair())}${noteHtml}`,
    copy: `<p class="smp-prose">For the grid below, the shortest path has length <b>5</b>.</p>${pair()}`,
    collapsible: `<details class="smp smp-det"><summary>Example 1 · input and output</summary>${pair()}</details>`,
  }[layout];
  const statement = `<div class="stm stm-mixed">
      <section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path from the top-left cell to the bottom-right, or −1 when none exists.</p></section>
      <section class="stm-s stm-spec"><h2>Input</h2><p>The first line holds two integers, n and m.</p></section>
      <section class="stm-s stm-spec"><h2>Output</h2><p>One integer, the length of the shortest path.</p></section>
      <section class="stm-s stm-terminal"><h2>Samples</h2>${SAMPLE}</section>
    </div>`;
  const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
  const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
  const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
  const layoutHtml = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
  return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layoutHtml);
}

/* Motion is judged by watching one surface change, so every level is drawn on the recorded task page
 * with the state named on it, and the reduced-motion frame is drawn beside it rather than described. */
/* A still cannot show motion, so the level is played: each surface moves on its own budget, once, and
 * the time it took is printed beside it. Reduced motion is a separate chip that plays nothing. */
function motionPage(level) {
  const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
  const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
  const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
  const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
  const submit = `<button type="button" class="tl-btn primary ml-submit" data-probe="submit">Submit</button>`;
  const pane = `<div class="tpp-pane">${editor}${submit}<div class="vd-pane ml-pane run" data-run="${level}" data-probe="pane"></div></div>`;
  const page = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div>${pane}</div>`;
  window.MOTION_PENDING = { level };
  return tasksPage(`<span class="tl-h">Get a task</span>`, recordedTopicColumn(""), page);
}

/* The run plays once: each test is a skeleton until its turn, the running one pulses, and its answer
 * lands with the animation the chosen option names. */
function motionRun(level) {
  const run = document.querySelectorAll("#stage .run");
  const pane = run[run.length - 1];
  if (!pane || pane.dataset.started === "1") return !!pane;
  pane.dataset.started = "1";
  const TESTS = [["1", "AC"], ["2", "AC"], ["3", "WA"], ["4", "AC"], ["5", "AC"]];
  pane.innerHTML = `<p class="vd-sub">Subtask 1 · 20 points <span class="run-count"><b data-probe="passed">0</b> passed · <b data-probe="failed">0</b> failed</span></p><div class="vd-table" data-play="${level}">
    ${TESTS.map(([i]) => `<div class="vd-row run-row" data-test="${i}" data-state="waiting"><span class="tl-dim">#${i}</span><span class="run-state skel"></span><span class="tl-dim">—</span><span class="tl-dim">—</span></div>`).join("")}
  </div><p class="run-log"></p>`;
  let passed = 0;
  let failed = 0;
  const tally = () => {
    pane.querySelector('[data-probe="passed"]').textContent = String(passed);
    pane.querySelector('[data-probe="failed"]').textContent = String(failed);
  };
  const rows = [...pane.querySelectorAll(".run-row")];
  const log = pane.querySelector(".run-log");
  const step = 260;
  TESTS.forEach(([i, state], index) => {
    setTimeout(() => {
      const row = rows[index];
      row.dataset.state = "run";
      /* Each design names the live test in its own way: dots, a turning row, a lengthening trail. */
      const LIVE = {
        "pulse-dots": `<span class="run-state running"><i></i><i></i><i></i></span>`,
        "row-flip": `<span class="run-state turning">running…</span>`,
        "graph-draw": `<span class="run-state drawing"><i style="width:${20 + index * 16}px"></i></span>`,
        celebration: `<span class="run-state running"><i></i><i></i><i></i></span>`,
      }[level] || `<span class="run-state running"><i></i><i></i><i></i></span>`;
      row.querySelector(".run-state").outerHTML = LIVE;
      log.textContent = `test ${i} · running`;
    }, step * index + 120);
    setTimeout(() => {
      const row = rows[index];
      row.dataset.state = state;
      row.querySelector(".run-state").outerHTML = `<span class="vd-pill vd-${state.toLowerCase()}">${state}</span>`;
      row.querySelectorAll(".tl-dim")[1].textContent = "0.01 s";
      row.querySelectorAll(".tl-dim")[2].textContent = "4 MB";
      row.classList.add("landed");
      if (state === "AC") passed += 1; else failed += 1;
      tally();
      log.textContent = `test ${i} · ${state}`;
      if (index === TESTS.length - 1) {
        pane.insertAdjacentHTML("beforeend", `<div class="run-final ${level === "celebration" ? "win" : ""}"><b>${level === "celebration" ? "Accepted" : "Wrong answer on test 3"}</b><span>${level === "celebration" ? "20 of 20 points" : "10 of 20 points"}</span></div>`);
      }
    }, step * index + 300);
  });
}


/* Every duration is played on the same three surfaces at once, because the question is what the reader
 * feels while three things happen together, not what a number says. */
function timingPage(timing) {
  const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
  const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
  const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
  const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
  const submit = `<button type="button" class="tl-btn primary ml-submit timing-submit">Submit</button>`;
  const pane = `<div class="tpp-pane">${editor}${submit}<div class="vd-pane timing-pane" data-probe="pane"></div><p class="run-log" data-probe="log"></p></div>`;
  const page = `<div class="tpp tpp-two tpp-resize timing" data-timing="${timing.label}"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div>${pane}</div>`;
  window.TIMING_PENDING = timing;
  return tasksPage(`<span class="tl-h">Get a task</span>`, recordedTopicColumn(""), page);
}

/* The three surfaces take turns but share the duration: press, then the pane, then the win card. */
function timingRun(timing) {
  const pages = document.querySelectorAll("#stage .timing");
  const page = pages[pages.length - 1];
  if (!page || page.dataset.started === "1") return !!page;
  page.dataset.started = "1";
  page.style.setProperty("--timing", `${timing.ms}ms`);
  page.style.setProperty("--timing-curve", timing.curve);
  const pane = page.querySelector('[data-probe="pane"]');
  const log = page.querySelector('[data-probe="log"]');
  const btn = page.querySelector(".timing-submit");
  const marks = [];
  const say = (what, at) => { marks.push(`${what} ${at} ms`); log.textContent = marks.join(" · "); };
  say("press", timing.ms);
  btn.classList.add("timing-pressed");
  setTimeout(() => {
    btn.classList.remove("timing-pressed");
    pane.innerHTML = `<div class="vd-table"><div class="vd-row"><span class="tl-dim">#1</span><span class="vd-pill vd-ac">AC</span><span class="tl-dim">0.01 s</span><span class="tl-dim">4 MB</span></div></div><div class="run-final win timing-win"><b>Accepted</b><span>20 of 20 points</span></div>`;
    say("pane", timing.ms);
    say("win card", timing.ms);
  }, timing.ms + 60);
}
/* Progress is the learner's place on a track, so it is drawn in the header band the record already
 * fixed, and the five behaviours are played on that same rung rather than described. */
function progressPage(optId) {
  const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
  const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
  const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
  const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
  const extras = {
    confetti: `<div class="pa-conf" data-probe="confetti"><span>✓</span><span>✓</span><span>✓</span></div>`,
    streak: `<div class="pa-streak"><span>6</span><span>day streak</span></div>`,
    count: `<b class="pa-big" data-probe="count">0</b><span class="pa-unit">% of stage 2</span>`,
  }[optId] || "";
  const bar = ["static", "fill"].includes(optId)
    ? `<div class="pp-prog ${optId === "fill" ? "pa-fill" : ""}" data-probe="bar"><i style="width:${optId === "fill" ? 0 : 62}%"></i></div>`
    : "";
  const page = `<div class="progpage" data-progress="${optId}">
    <div class="prog-head"><span class="tl-h">TOI-Zero · Stage 2</span><div class="prog-place">${bar}${extras}</div></div>
    <div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>
  </div>`;
  return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), page);
}

/* The behaviour is played once: a bar fills, a number counts, marks pop, a streak settles. */
function progressCycle(optId) {
  const pages = document.querySelectorAll("#stage .progpage");
  const page = pages[pages.length - 1];
  if (!page || page.dataset.started === "1") return !!page;
  page.dataset.started = "1";
  const bar = page.querySelector('[data-probe="bar"] i');
  const count = page.querySelector('[data-probe="count"]');
  if (optId === "fill" && bar) requestAnimationFrame(() => { bar.style.width = "62%"; });
  if (optId === "count" && count) {
    let n = 0;
    const tick = setInterval(() => { n += 2; count.textContent = String(Math.min(n, 62)); if (n >= 62) clearInterval(tick); }, 40);
  }
  if (optId === "confetti") page.querySelectorAll('[data-probe="confetti"] span').forEach((m, i) => { m.style.animationDelay = `${i * 120}ms`; });
}
const ERROR_TERMINAL = `<div class="ep"><div class="ep-inner"><div class="ep-tui" role="dialog" aria-label="The bank did not answer">
        <div class="ep-tui-bar"><i></i><i></i><i></i><span>cms-learn — tasks</span></div>
        <div class="ep-tui-log"><span>$ open tasks</span><span><b>error 503</b> the bank did not answer</span><span>what next?</span></div>
        <button type="button" class="ep-tui-opt kbd" data-probe="opt"><span>›</span>try again<em>enter</em></button>
        <button type="button" class="ep-tui-opt" data-probe="opt"><span>›</span>back to the bank</button>
        <button type="button" class="ep-tui-opt" data-probe="opt"><span>›</span>report this</button>
        <label class="ep-tui-prompt"><span>$</span><input class="tk-i" data-probe="type" placeholder="type a command" readonly></label>
      </div></div></div>`;

const APPLY = {
  energy: (optId) => taskPage({ energy: ENERGY[optId] ?? TODAY_ENERGY }),
  technicality: (optId) => taskPage({ energy: levelFor("energy"), register: optId }) + casesFor(optId, levelFor("energy")),
  era: (optId) => taskPage({ energy: levelFor("energy"), era: optId }),
  logo: (optId) => taskPage({ energy: levelFor("energy"), logo: optId }),
  ground: (optId) => taskPage({ energy: levelFor("energy"), ground: demoFor("ground", optId), groundId: optId }),
  accent: (optId) => taskPage({ energy: levelFor("energy"), accent: demoFor("accent", optId) }),
  "accent-count": (optId) => taskPage({ energy: levelFor("energy"), brandId: optId }),
  contrast: (optId) => taskPage({ energy: levelFor("energy"), contrastId: optId }),
  scheme: (optId) => {
    const d = demoFor("scheme", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const face = (set, label) => `<div class="pair-label">${label}</div>${taskPage({
      energy: levelFor("energy"),
      ground: { bg: set.bg, ink: set.ink },
      accent: { bg: set.acc, on: set.inkOn },
    })}`;
    return `<div class="pair">${face(d.dark, "Dark")}${face(d.light, "Light")}</div>`;
  },
  measure: (optId) => {
    const d = demoFor("measure", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    return taskPage({
      energy: levelFor("energy"),
      measure: d.ch >= 110 ? "none" : `${d.ch}ch`,
      paragraph: STATEMENT,
    });
  },
  "base-size": (optId) => {
    const option = demoFor("base-size", optId);
    if (!option && optId !== "fluid") return taskPage({ energy: levelFor("energy") });
    if (optId === "fluid") {
      const ratio = Number((answers.scale && answers.scale.sel[0]) || 1.25) || 1.25;
      const fluid = "clamp(14px, 0.875rem + 0.4vw, 17px)";
      return taskPage({
        energy: levelFor("energy"),
        scale: {
          "s-1": `calc(${fluid} / ${ratio})`,
          s0: fluid,
          s1: `calc(${fluid} * ${ratio})`,
          s3: `calc(${fluid} * ${+(ratio ** 3).toFixed(3)})`,
        },
      });
    }
    return taskPage({ energy: levelFor("energy"), scale: recordedScale(option.size) });
  },
  scale: (optId) => {
    const d = demoFor("scale", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const scale = optId === "fixed"
      ? { "s-1": "11px", s0: "14px", s1: "17px", s3: "22px" }
      : ratioScale(d.ratio);
    return taskPage({ energy: levelFor("energy"), scale });
  },
  "display-face": (optId) => {
    const d = DISPLAY_STACK[optId];
    if (!d) return taskPage({ energy: levelFor("energy") });
    const base = fontsFromRecord();
    return taskPage({
      energy: levelFor("energy"),
      fonts: { ui: base.ui, prose: base.prose, title: d.title, thai: d.thai, code: base.code },
    });
  },
  "thai-face": (optId) => {
    const face = THAI_STACK[optId];
    if (!face) return taskPage({ energy: levelFor("energy") });
    const latin = LATIN_STACK[(answers["latin-face"] && answers["latin-face"].sel[0]) || ""] || "'Arundina Sans Mono', monospace";
    const thai = optId === "native" ? "'Inter', system-ui, sans-serif" : `'Inter', ${face}, sans-serif`;
    return taskPage({
      energy: levelFor("energy"),
      lang: "th",
      fonts: { ui: `${latin}, ${face}, sans-serif`, prose: `${latin}, ${face}, sans-serif`, title: thai, code: CODE_FACE, thai },
    });
  },
  "latin-face": (optId) => {
    const face = LATIN_STACK[optId];
    if (!face) return taskPage({ energy: levelFor("energy") });
    const thai = THAI_STACK[(answers["thai-face"] && answers["thai-face"].sel[0]) || ""] || "'Noto Sans Thai'";
    const stack = optId === "arundina" ? face : `${face}, ${thai}, sans-serif`;
    return taskPage({ energy: levelFor("energy"), fonts: { ui: stack, prose: stack, title: stack, code: CODE_FACE } });
  },
  pairing: (optId) => {
    const MONO = "'Arundina Sans Mono', ui-monospace, monospace";
    const CODING = "'JetBrains Mono', 'JetBrainsMono NF', ui-monospace, monospace";
    const SANS = "'Noto Sans Thai', 'Noto Sans', system-ui, sans-serif";
    const SERIF = "'Noto Serif Thai', 'DejaVu Serif', Georgia, serif";
    const FONTS = {
      "one-mono": { ui: MONO, prose: MONO, code: MONO },
      "mono-sans": { ui: SANS, prose: SANS, code: CODING },
      "sans-only": { ui: SANS, prose: SANS, code: SANS },
      "serif-sans": { ui: SANS, prose: SERIF, code: SANS },
      "serif-mono": { ui: SERIF, prose: SERIF, code: CODING },
      "mono-serif": { ui: MONO, prose: SERIF, code: MONO },
      three: { ui: SANS, title: SERIF, prose: SANS, code: CODING },
    };
    const fonts = FONTS[optId];
    if (!fonts) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), fonts });
  },
  "colour-hierarchy": (optId) => channels("colour-hierarchy", optId),
  shell: (optId) => {
    const type = SHELL_TYPES[optId];
    if (!type) return taskPage({ energy: levelFor("energy") });
    return shellFrame(type);
  },
  credits: (optId) => {
    const ACTS = {
      "earn-solve": `<span class="tl-h">Get a task</span>
        <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
        <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>
        <span class="tl-note">Balance 15 ◈ · +10 for each task you solve</span>`,
      "earn-daily": `<span class="tl-h">Get a task</span>
        <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
        <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>
        <span class="tl-note">Today's allowance 20 ◈ · +5 for showing up</span>`,
      "free-cooldown": `<span class="tl-h">Get a task</span>
        <span class="tl-btn primary">Random task</span>
        <span class="tl-btn">New task</span>
        <span class="tl-note">Next random in 4 min</span>`,
      "free-scoped": `<span class="tl-h">Get a task</span>
        <span class="tl-btn primary">Random in bfs, graphs</span>
        <span class="tl-btn">New in bfs, graphs</span>
        <span class="tl-note">Widen the topics to reach the rest</span>`,
      "priced-band": `<span class="tl-h">Get a task</span>
        <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
        <span class="tl-btn">Above your band <span class="tl-cost">−15 ◈</span></span>
        <span class="tl-note">Band 1100 to 1400 · balance 15 ◈</span>`,
    }[optId];
    if (!ACTS) return taskPage({ energy: levelFor("energy") });
    const frame = shellFrame("top", "--ppw:1024px", tasksPage(ACTS));
    return frame;
  },
  "statement-mode": (optId) => {
    const SM = ["mixed", "book", "spec", "terminal", "wiki", "conversation"];
    if (!SM.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const text = "You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path from the top-left cell to the bottom-right, or −1 when none exists.";
    const sections = [["Statement", text], ["Input", "The first line holds two integers, n and m. The next n lines hold the grid."], ["Output", "One integer, the length of the shortest path."], ["Constraints", "1 ≤ n, m ≤ 1000. Time limit 1 second, memory 256 MB."], ["Samples", "See the example below."]];
    /* The mix gives each section the form its content asks for; the tones give all five one form. */
    const VOICE = { Statement: "article", Input: "spec", Output: "spec", Constraints: "spec", Samples: "terminal" };
    const body = sections.map(([h, p]) => {
      const voice = optId === "mixed" ? VOICE[h] : optId;
      return `<section class="stm-s stm-${voice}" data-voice="${voice}"><h2>${h}</h2><p>${p}</p></section>`;
    }).join("");
    const statement = `<div class="stm ${optId === "mixed" ? "stm-mixed" : `stm-${optId}`}">${body}</div>`;
    const editor = `<div class="tpp-ed"><div class="tpp-ed-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><pre class="tpp-code">#include &lt;bits/stdc++.h&gt;
using namespace std;

int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}</pre></div>`;
    const BODY = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}<button type="button" class="tpp-fold" aria-expanded="true">collapse</button></div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), BODY);
  },
  gamification: (optId, optIds) => {
    const G = {
      none: ["No mechanic", "Progress is the work itself: a task is solved or it is not."],
      tokens: ["Credits", "15 ◈ · earned by solving, spent on a random or a new task."],
      rungs: ["Rungs", "Stage 2 · rung 3 of 5."],
      badges: ["Badges", "First graph solve · ten in a row · night owl."],
      streak: ["Streak", "6 days in a row."],
      leaderboard: ["Leaderboard", "12th of 40 in your cohort, up 3 this week."],
      xp: ["Experience", "Level 7 · 340 of 500 to level 8."],
      daily: ["Daily challenge", "One task a day, chosen by the calendar."],
      unlock: ["Unlocks", "Stage 3 opens at 60% of stage 2."],
    };
    const picked = (optIds || []).map((id) => G[id]).filter(Boolean);
    if (!picked.length) return taskPage({ energy: levelFor("energy") });
    const rows = picked.map(([k, v]) => `<div class="gm-row"><b>${k}</b><span>${v}</span></div>`).join("");
    const body = `<div class="gm">${rows}<div class="gm-note">${picked.length} mechanics, as a learner would meet them. Click a chip to add or remove one.</div></div>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Mechanic</h1>${body}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "stage-card": (optId, optIds) => {
    const C = {
      title: ["Title", "Graphs"],
      description: ["Description", "Traversal, shortest paths, and the shapes they live in."],
      band: ["Difficulty band", "1000 to 1500"],
      tags: ["Topic tags", "bfs · dfs · dijkstra"],
      count: ["Done / total", "7 of 19"],
      next: ["The next task", "Shortest Path in a Grid"],
      bar: ["Progress bar", "37% · a bar under the count"],
      empty: ["Honest empty state", "No task in the bank serves this stage yet."],
      unlock: ["Lock state", "Locked until stage 1 is finished."],
    };
    const picked = (optIds || []).map((id) => C[id]).filter(Boolean);
    if (!picked.length) return taskPage({ energy: levelFor("energy") });
    const rows = picked.map(([k, v]) => `<div class="sc-row"><b>${k}</b><span>${v}</span></div>`).join("");
    const body = `<div class="sc">${rows}<div class="sc-note">${picked.length} stage-card fields, as a card would carry them. Click a chip to add or remove one.</div></div>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Stage card field</h1>${body}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "statement-sections": (optId, optIds) => {
    const S = {
      statement: ["The statement", "You are given a grid of n rows and m columns."],
      input: ["Input", "The first line holds n and m."],
      output: ["Output", "Print one integer, the minimum number of steps."],
      constraints: ["Constraints", "1 ≤ n, m ≤ 2000 · 1 s · 256 MB"],
      examples: ["Examples", "3 4 / .#.. → 5"],
      explanation: ["Explanation of the example", "The route goes down twice, then right once."],
      subtasks: ["Subtasks", "60 points when n ≤ 200, 100 in full"],
      notes: ["Notes", "Cells are 0-indexed in the sample but not in the text."],
      hints: ["Hints", "Try a queue before a heap."],
      source: ["Source", "TOI 2019, adapted"],
      editorial: ["Editorial", "A breadth-first search over cells."],
      tags: ["Tags", "bfs · queue · shortest path"],
    };
    const picked = (optIds || []).map((id) => S[id]).filter(Boolean);
    if (!picked.length) return taskPage({ energy: levelFor("energy") });
    const rows = picked.map(([k, v]) => `<div class="ss-row"><b>${k}</b><span>${v}</span></div>`).join("");
    const body = `<div class="ss">${rows}<div class="ss-note">${picked.length} sections, as a statement would read them. Click a chip to add or remove one.</div></div>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Statement section</h1>${body}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "progress-metrics": (optId, optIds) => {
    const M = {
      attempts: ["Attempts", "48 submissions"],
      solves: ["Solves", "31 tasks solved"],
      "per-topic": ["Per topic", "bfs 9 · graphs 7 · dp 4"],
      "per-stage": ["Per stage", "stage 1 done · stage 2 40%"],
      accuracy: ["Accuracy", "65% of attempts accepted"],
      streak: ["Streak", "6 days"],
      time: ["Time on task", "median 14 min"],
      recent: ["Recent", "last 5: AC, WA, AC, TLE, AC"],
      weakest: ["Weakest topic", "geometry, 3 of 11"],
      compare: ["Compared", "you are 12th of 40 in your cohort"],
    };
    const picked = (optIds || []).map((id) => M[id]).filter(Boolean);
    if (!picked.length) return taskPage({ energy: levelFor("energy") });
    const rows = picked.map(([k, v]) => `<div class="pm-row"><b>${k}</b><span>${v}</span></div>`).join("");
    const body = `<div class="pm">${rows}<div class="pm-note">${picked.length} metrics, as the record would show them. Click a chip to add or remove one.</div></div>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Progress metric</h1>${body}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "task-card": (optId, optIds) => {
    const EXTRA = {
      rung: ["Rung", "TOI-Silver"],
      stage: ["Stage", "Stage 2"],
      acceptance: ["Accept", "38%"],
      time: ["Time", "21 min"],
      source: ["Source", "TOI 2023"],
      author: ["Author", "S. Prasert"],
      limits: ["Limits", "1 s · 256 MB"],
      example: ["Preview", "A grid of free and blocked cells…"],
      hints: ["Hints", "2 · 5 ◈"],
    };
    /* The four columns the table decision already fixed, then every fact the operator adds. */
    const picked = (optIds || []).filter((id) => EXTRA[id]);
    const cols = [["Task", "Shortest Path in a Grid"], ["Difficulty", "1200"], ["Topic", "bfs"], ["State", "solved"]]
      .concat(picked.map((id) => EXTRA[id]));
    const grid = `grid-template-columns: 260px repeat(${cols.length - 1}, minmax(96px, auto))`;
    const head = `<div class="tc-row head" style="${grid}">${cols.map(([k]) => `<span>${k}</span>`).join("")}</div>`;
    const row = (title, diff, topic, state, vals) => `<div class="tc-row" style="${grid}">${cols.map(([k, v], i) => {
      const text = i === 0 ? title : i === 1 ? diff : i === 2 ? topic : i === 3 ? state : vals[i - 4];
      return `<span>${text}</span>`;
    }).join("")}</div>`;
    const vals = picked.map((id) => EXTRA[id][1]);
    const table = `<div class="tl-table tc-table">${head}${row("Shortest Path in a Grid", 1200, "bfs", "solved", vals)}${row("Range Sum Queries", 1400, "graphs", "open", vals)}</div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), table);
  },
  "verdict-fields": (optId, optIds) => {
    const F = {
      state: ["Verdict", "Wrong answer"],
      tests: ["Tests", "8 of 10 passed"],
      "per-test": ["Each test", "1 AC · 2 WA · 3 AC · 4 TLE"],
      "first-fail": ["First failure", "test 24, input 7 9"],
      diff: ["Expected vs actual", "expected 5, got 4"],
      compiler: ["Compiler", "main.cpp:12:5 error: expected ';'"],
      limits: ["Resources", "1.02 s of 1 s · 240 of 256 MB"],
      subtask: ["Subtasks", "subtask 2 failed, 30 points lost"],
      history: ["History", "3rd attempt on this task"],
      explain: ["Plain explanation", "Your route reaches the corner in 6 steps, not 5"],
      queue: ["Queue", "judged 4 s ago, position 1"],
    };
    const picked = (optIds || []).map((id) => F[id]).filter(Boolean);
    if (!picked.length) return taskPage({ energy: levelFor("energy") });
    const rows = picked.map(([k, v]) => `<div class="vf-row"><span class="vf-k">${k}</span><span class="vf-v">${v}</span></div>`).join("");
    const body = `<div class="vf">${rows}<div class="vf-note">${picked.length} verdict fields, rendered as a verdict would read them. Click a chip to add or remove one.</div></div>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Verdict field</h1>${body}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "locale-first-visit": (optId) => {
    const LANG = { "always-base": "en", "accept-base": "th", "thai-first": "th" }[optId];
    if (!LANG) return taskPage({ energy: levelFor("energy") });
    const W = {
      en: { nav: ["Curriculum", "Tasks", "Progress"], h1: "Tasks", lede: "2 tasks match the chosen topics",
            row1: "Shortest Path in a Grid", row2: "Range Sum Queries", state1: "solved", state2: "open",
            hint: "arrives in English · the browser asked for Thai" },
      th: { nav: ["หลักสูตร", "โจทย์", "ความก้าวหน้า"], h1: "โจทย์", lede: "พบ 2 โจทย์ที่ตรงกับหัวข้อที่เลือก",
            row1: "เส้นทางสั้นที่สุดในตาราง", row2: "ผลรวมของช่วงข้อมูล", state1: "แก้แล้ว", state2: "เปิดอยู่",
            hint: "arrives in Thai · the browser asked for Thai" },
    }[LANG];
    const page = `<div class="loc-lang" data-lang="${LANG}"><div class="loc-hint">${W.hint}</div></div>`;
    const table = `<div class="tl-table"><div class="tl-row head"><span>${LANG === "th" ? "โจทย์" : "Task"}</span><span>${LANG === "th" ? "ความยาก" : "Difficulty"}</span><span>${LANG === "th" ? "หัวข้อ" : "Topic"}</span><span>${LANG === "th" ? "สถานะ" : "State"}</span></div><div class="tl-row"><span>${W.row1}</span><span class="tl-dim">1200</span><span class="tl-dim">bfs</span><span class="tl-dim">${W.state1}</span></div><div class="tl-row"><span>${W.row2}</span><span class="tl-dim">1400</span><span class="tl-dim">graphs</span><span class="tl-dim">${W.state2}</span></div></div>`;
    const main = `<p class="tl-count">${W.lede}</p>${table}`;
    const built = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), page + main);
    return built.replace('<h1 class="hm-h">Tasks</h1>', `<h1 class="hm-h">${W.h1}</h1>`);
  },
  "lang-display": (optId) => {
    const MISSING = optId === "fallback"
      ? `<p class="pp-p" lang="th">กำหนดตารางขนาด n แถว m คอลัมน์</p><p class="pp-p ld-en" lang="en">You are given a grid of n rows and m columns. (Thai not available yet — showing English.)</p>`
      : optId === "label"
      ? `<div class="ld-label">Translation in progress · <span class="ld-en-inline">shown in English</span></div><p class="pp-p" lang="en">You are given a grid of n rows and m columns.</p>`
      : optId === "block"
      ? `<div class="ld-block"><b>Thai translation not ready</b><span>This statement is available in English only.</span><span class="tl-btn">Read in English</span></div>`
      : optId === "parallel"
      ? `<p class="pp-p" lang="th">กำหนดตารางขนาด n แถว m คอลัมน์ แต่ละช่องเป็นช่องว่าง</p><p class="pp-p ld-en" lang="en">You are given a grid of n rows and m columns.</p>`
      : optId === "perfield"
      ? `<div class="ld-field"><span class="ld-label">Input</span><p class="pp-p" lang="en">A grid of n rows and m columns.</p></div><div class="ld-field"><span class="ld-label">Output</span><p class="pp-p" lang="th">จำนวนก้าวที่น้อยที่สุด</p></div>`
      : `<p class="pp-p" lang="th">ไม่พบฉบับแปลสำหรับภาษานี้ — <span class="ld-en-inline">only complete locales are offered</span></p>`;
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Missing translation</h1>${MISSING}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "reduced-motion": (optId) => {
    const POLICY = {
      always: { motion: "honour", forced: "auto", toggle: false },
      "motion-only": { motion: "honour", forced: "none", toggle: false },
      optin: { motion: "off", forced: "auto", toggle: true },
      ignore: { motion: "none", forced: "none", toggle: false },
    }[optId];
    if (!POLICY) return taskPage({ energy: levelFor("energy") });
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const run = `<div class="rm-run"><p class="vd-sub">Subtask 1 · running</p><div class="rm-row"><span class="tl-dim">#1</span><span class="run-state running"><i></i><i></i><i></i></span><span class="tl-dim">—</span></div><div class="rm-row"><span class="tl-dim">#2</span><span class="run-state running"><i></i><i></i><i></i></span><span class="tl-dim">—</span></div><div class="run-final win"><b>Accepted</b><span>20 of 20 points</span></div></div>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}${run}</div></div>`;
    const ACTS = `<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`;
    let page = tasksPage(ACTS, "", layout)
      .replace('<div class="pp"', `<div class="pp" data-rm="${POLICY.motion}" style="forced-color-adjust:${POLICY.forced}"`);
    if (POLICY.toggle) {
      page = shellFrame("top", "--ppw:1024px", page).replace('<span>ไทย / EN</span>', `<select class="lng-sel" aria-label="Language"><option selected>English</option><option>ไทย</option></select><button type="button" class="th-icon rm-toggle" aria-pressed="true" title="Reduce motion">✓ motion off</button>`);
    }
    return page;
  },
  "lang-switch": (optId) => {
    const HEADER = {
      link: `<a class="lng-link" href="#" aria-label="Switch language">ไทย</a>`,
      select: `<select class="lng-sel" aria-label="Language"><option selected>English</option><option>ไทย</option></select>`,
      segmented: `<span class="lng-seg" role="group" aria-label="Language"><span class="on" aria-current="true">English</span><span>ไทย</span></span>`,
      footer: "",
      inline: "",
    }[optId];
    if (HEADER === undefined) return taskPage({ energy: levelFor("energy") });
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""));
    let html = shellFrame("top", "--ppw:1024px", page.replace("</aside>", "</aside>").replace('<main class="tl-main">', '<main class="tl-main">'));
    /* The header carries the switch, or it carries nothing because the switch lives elsewhere. */
    html = html.replace("<span>ไทย / EN</span>", HEADER);
    if (optId === "footer") {
      html = html.replace('</div></div>', `</div><div class="lng-foot"><span class="lng-seg" role="group" aria-label="Language"><span>ไทย</span><span class="on" aria-current="true">EN</span></span><span class="lng-foot-l">Change language</span></div></div>`);
    }
    if (optId === "inline") html = html.replace('<h1 class="hm-h">Tasks</h1>', '<h1 class="hm-h">Tasks <a class="lng-inline" href="#" aria-label="Switch to Thai">· ภาษาไทย</a></h1>');
    return html;
  },
  "theme-toggle": (optId) => {
    const OPT = ["header", "settings", "menu", "os", "cycling"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const lang = `<select class="lng-sel" aria-label="Language"><option selected>English</option><option>ไทย</option></select>`;
    const CONTROL = {
      header: `<button type="button" class="th-icon" aria-label="Switch theme" title="Theme">◐</button>`,
      settings: `<a class="th-link" href="/settings">Settings</a>`,
      menu: `<span class="th-menu"><button type="button" class="th-icon" aria-label="Account menu" aria-expanded="true">A ▾</button><span class="th-drop"><span class="th-row">Profile</span><span class="th-row on">Theme · Dark</span><span class="th-row">Sign out</span></span></span>`,
      os: "",
      cycling: `<button type="button" class="th-icon th-cycle" aria-label="Theme: dark, then light, then system"><span class="th-dots"><i class="on"></i><i></i><i></i></span></button>`,
    }[optId];
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    const ACTS = `<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`;
    const page = shellFrame("top", "--ppw:1024px", tasksPage(ACTS, "", layout));
    return page.replace('<span>ไทย / EN</span>', `${lang}${CONTROL}`);
  },
  "motion-curve": (optId) => {
    const CURVE = {
      linear: { ms: 400, curve: "linear", label: "400 ms · linear" },
      "ease-out": { ms: 400, curve: "cubic-bezier(.2,.8,.2,1)", label: "400 ms · ease-out" },
      "ease-in-out": { ms: 400, curve: "ease-in-out", label: "400 ms · ease-in-out" },
      spring: { ms: 400, curve: "cubic-bezier(.34,1.56,.64,1)", label: "400 ms · spring" },
    }[optId];
    if (!CURVE) return taskPage({ energy: levelFor("energy") });
    return timingPage(CURVE);
  },
  "progress-anim": (optId) => {
    const OPT = ["static", "fill", "count", "confetti", "streak"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    window.PROGRESS_PENDING = optId;
    return progressPage(optId);
  },
  sound: (optId) => {
    const S = { none: "", chime: "A short chime on a verdict.", both: "A chime on a verdict and a click on submit.", optin: "Off by default; a sound setting with a preview." }[optId];
    if (S === undefined) return taskPage({ energy: levelFor("energy") });
    const page = tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Sound</h1><div class="tl-empty">${S || "Silent: the interface makes no sound."}</div>${optId === "optin" ? `<span class="tl-btn">Sound: off · preview</span>` : ""}</main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "text-size": (optId) => {
    const OPT = ["none", "three", "slider", "account", "compact"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const CONTROL = {
      none: "",
      three: `<span class="tx-ctrl" role="group" aria-label="Text size"><button type="button" class="tx-step">A−</button><span class="tx-step on" aria-current="true">A</span><button type="button" class="tx-step">A+</button></span>`,
      slider: `<span class="tx-ctrl"><input type="range" min="1" max="3" step="1" value="3" class="ts-range" aria-label="Text size"></span>`,
      account: `<span class="tx-ctrl tx-acc">Text size 125% · in account settings</span>`,
      compact: `<span class="tx-ctrl" role="group" aria-label="Text density"><span class="tx-step on" aria-current="true">Compact</span><span class="tx-step">Comfortable</span></span>`,
    }[optId];
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow" data-surface="editor"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const statement = `<div class="stm stm-mixed" data-surface="statement"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path from the top-left cell to the bottom-right, or −1 when none exists.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    const page = shellFrame("top", "--ppw:1024px", tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout));
    const scale = optId === "none" || optId === "compact" ? 1 : 1.25;
    const mode = optId === "compact" ? "compact" : "scale";
    return page
      .replace('<div class="pp"', `<div class="pp" data-text="${mode}" style="--tx-scale: ${scale}"`)
      .replace('<span>ไทย / EN</span>', `<select class="lng-sel" aria-label="Language"><option selected>English</option><option>ไทย</option></select>${CONTROL}`);
  },
  focus: (optId) => {
    const FO = ["default", "ring", "double", "underline", "hc"];
    if (!FO.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const submit = `<button type="button" class="tl-btn primary fo-target">Submit</button><p class="fo-note">${optId === "hc" ? "nothing is drawn here; only forced-colours mode shows a ring" : "the ring is drawn while the button holds keyboard focus"}</p>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}${submit}</div></div>`;
    const ACTS = `<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`;
    const page = tasksPage(ACTS, "", layout);
    window.FOCUS_PENDING = optId;
    return page.replace('<div class="pp"', `<div class="pp" data-fo="${optId}" style="--acc: #10b981"`);
  },
  "motion-duration": (optId) => {
    const MS = { "ms-100": 100, "ms-150": 150, "ms-250": 250, "ms-400": 400 }[optId];
    const TIMING = MS === undefined ? undefined : { ms: MS, curve: "ease-out", label: `${MS} ms` };
    if (!TIMING) return taskPage({ energy: levelFor("energy") });
    return timingPage(TIMING);
  },
  "muted-tone": (optId) => {
    const d = demoFor("muted-tone", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const line = `<div class="mu-line" style="color:${d.muted}">Secondary text in the muted tone — crumbs, metadata, captions.</div>`;
    const rule = d.rule ? `<div class="mu-rule" style="background:${d.rule}"></div><div class="mu-line" style="color:#a3988a;font-size:11.5px">A rule in the quiet tone: ${d.rule} at ${d.ruleRatio}:1 (non-text)</div>` : "";
    return `<div class="pp"><div class="mu">
      <h1 class="hm-h">The muted tone</h1>
      ${line}
      ${rule}
      <div class="mu-meta">${d.muted} · ${d.ratio}:1 against ${d.floor}:1 floor${d.nonText ? " · non-text role" : ""}</div>
    </div></div>`;
  },
  "status-hues": (optId) => {
    const d = demoFor("status-hues", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const [ok, warn, bad, info] = d.colors;
    const [okR, warnR, badR, infoR] = d.ratios || [];
    const cell = (mark, label, hue, detail, ratio) => `<div class="ss-cell" style="border-color:${hue}33;background:${hue}12">
      <b style="color:${hue}">${mark} ${label}</b><span>${detail}</span>
      ${ratio ? `<span class="ss-ratio">${hue} · ${ratio}:1</span>` : `<span class="ss-ratio">${hue}</span>`}</div>`;
    return `<div class="pp"><div class="ss">
      <h1 class="hm-h">Judgement hues</h1>
      ${cell("✓", "Accepted", ok, "10 / 10 tests", okR)}
      ${cell("!", "Warning", warn, "241 / 256 MB", warnR)}
      ${cell("✕", "Wrong answer", bad, "test 24 of 30", badR)}
      ${cell("i", "Queued", info, "position 3", infoR)}
    </div></div>`;
  },
  "surface-ramp": (optId) => {
    const d = demoFor("surface-ramp", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const swatch = (label, value) => `<div class="sr-sw"><span class="sr-chip" style="background:${value}"></span><span class="sr-k">${label}</span><span class="sr-v">${value}</span></div>`;
    const panel = (label, value) => `<div class="sr-panel" style="background:${value}"><span>${label}</span><span class="sr-v">${value}</span></div>`;
    return `<div class="pp"><div class="sr">
      <h1 class="hm-h">Surface ramp</h1>
      <div class="sr-panels">
        ${panel("Ground", "#141210")}
        ${panel("Surface", d.surface)}
        ${panel("Surface 2", d.surface2)}
        ${panel("Surface 3", d.surface3)}
      </div>
      <div class="sr-list">
        ${swatch("border", d.border)}
        ${swatch("border-strong", d.borderStrong)}
        ${swatch("faint (text?)", d.faint)}
      </div>
      <p class="sr-faint" style="color:${d.faint}">Secondary text in the faint tone — this is where 7:1 matters.</p>
    </div></div>`;
  },
  "code-family": (optId) => {
    const CODE = {
      commit: "'Commit Mono', 'Noto Sans Thai', monospace",
      jetbrains: "'JetBrains Mono', 'Noto Sans Thai', monospace",
      "plex-mono": "'IBM Plex Mono', 'Noto Sans Thai', monospace",
      arundina: "'Arundina Sans Mono', monospace",
    }[optId];
    if (!CODE) return taskPage({ energy: levelFor("energy") });
    const base = fontsFromRecord();
    return taskPage({ energy: levelFor("energy"), fonts: { ui: base.ui, prose: base.prose, code: CODE, title: base.title, thai: base.thai } });
  },
  metaphor: (optId) => {
    const M = {
      console: { run: "Run", submit: "Submit", ok: "Accepted", frame: "" },
      workbook: { run: "Check answer", submit: "Hand in", ok: "Correct", frame: "Exercise 4 · Shortest paths" },
      classroom: { run: "Check my work", submit: "Hand in", ok: "Well done, that is correct", frame: "Lesson 4 · Shortest paths" },
      dojo: { run: "Try it", submit: "Grade me", ok: "Cleared", frame: "Belt 3 · Shortest paths" },
      textbook: { run: "Test the program", submit: "Submit", ok: "Correct", frame: "Section 4.2 · Shortest paths" },
      instrument: { run: "Run sample", submit: "Send to judge", ok: "Within limits", frame: "" },
      arcade: { run: "Go!", submit: "Send it", ok: "Nice one", frame: "Level 4" },
      coach: { run: "Try it", submit: "Show my answer", ok: "That works — well done", frame: "" },
      canvas: { run: "Run", submit: "Submit", ok: "Accepted", frame: "" },
      hybrid: { run: "Run", submit: "Submit", ok: "Accepted", frame: "Guided mode · switch to operator" },
    }[optId];
    if (!M) return taskPage({ energy: levelFor("energy") });
    let html = taskPage({ energy: levelFor("energy") });
    html = html.replace(/>Run tests</g, `>${M.run}<`).replace(/>Submit</g, `>${M.submit}<`).replace(/>All tests passed\.?</g, `>${M.ok}<`);
    /* Wording alone cannot separate a console from a canvas: both say "Run" and "Submit". The canvas
     * is a bare workspace, so it drops the bar and the breadcrumb entirely — a structural difference
     * the eye reads before any word. */
    if (optId === "canvas") {
      html = html.replace(/<div class="pp-top">[\s\S]*<\/div>/,"").replace(/<div class="pp-crumb">[\s\S]*<\/div>/,"");
    }
    if (M.frame) html = html.replace('<div class="pp-crumb">', `<div class="pp-frame">${M.frame}</div><div class="pp-crumb">`);
    return html;
  },
  "motion-level": (optId) => {
    const ML = ["pulse-dots", "row-flip", "graph-draw", "celebration"];
    if (!ML.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return motionPage(optId);
  },
  "orientation-line": (optId) => {
    const OPT = ["count", "caption-count", "heading-only"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const rows = [["Shortest Path in a Grid", "1200", "bfs", "solved"], ["Range Sum Queries", "1400", "graphs", "open"], ["Bracket Matching", "1000", "strings", "open"]];
    const head = `<div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>`;
    const body = rows.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join("");
    const orient = {
      count: `<p class="tl-count">24 tasks match your topics</p>`,
      "caption-count": `<p class="tl-count tl-cap">Stage 2 tasks that match your topics · 24</p>`,
      "heading-only": "",
    }[optId];
    const table = `${orient}<div class="tl-table">${head}${body}</div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), table);
  },
  paging: (optId) => {
    const SHAPE = {
      bar: `<div class="pg-bar"><span class="pg-range">Showing 1–20 of 84</span><span class="pg-ctl"><span class="pg-btn">First</span><span class="pg-btn">‹ Prev</span><span class="pg-num">page <b>1</b> of <b>5</b></span><span class="pg-btn">Next ›</span><span class="pg-btn">Last</span></span><span class="pg-size">20 per page ▾</span></div>`,
      "load-more": `<div class="pg-bar"><span class="pg-range">Showing 20 of 84</span><span class="pg-btn primary">Show 20 more</span></div>`,
      none: "",
    }[optId];
    if (SHAPE === undefined) return taskPage({ energy: levelFor("energy") });
    const rows = [["Shortest Path in a Grid", "1200", "bfs", "solved"], ["Range Sum Queries", "1400", "graphs", "open"], ["Bracket Matching", "1000", "strings", "open"], ["Grid Flood Fill", "1300", "bfs", "open"]];
    const head = `<div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>`;
    const body = rows.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join("");
    const table = `<div class="tl-table">${head}${body}</div>${SHAPE}`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), table);
  },
  "pager-anatomy": (optId) => {
    const SHAPE = {
      "controls-range": `<div class="pg-bar"><span class="pg-range">Showing 1–20 of 84</span><span class="pg-ctl"><span class="pg-btn">First</span><span class="pg-btn">‹ Prev</span><span class="pg-num">page <b>1</b> of <b>5</b></span><span class="pg-btn">Next ›</span><span class="pg-btn">Last</span></span><span class="pg-size">20 per page ▾</span></div>`,
      numbers: `<div class="pg-bar"><span class="pg-range">Showing 1–20 of 84</span><span class="pg-ctl pg-numbs"><span class="pg-btn">‹</span><span class="pg-num on">1</span><span class="pg-num">2</span><span class="pg-num">3</span><span class="pg-num">…</span><span class="pg-num">5</span><span class="pg-btn">›</span></span><span class="pg-size">20 per page ▾</span></div>`,
      compact: `<div class="pg-bar"><span class="pg-ctl"><span class="pg-btn">‹ Prev</span><span class="pg-num">1 of 5</span><span class="pg-btn">Next ›</span></span></div>`,
      jump: `<div class="pg-bar"><span class="pg-range">Showing 1–20 of 84</span><span class="pg-ctl"><input class="pg-box" value="1" aria-label="Page"> <span class="pg-num">of <b>5</b></span><span class="pg-btn">‹ Prev</span><span class="pg-btn">Next ›</span><span class="pg-btn">Last</span></span></div>`,
    }[optId];
    if (SHAPE === undefined) return taskPage({ energy: levelFor("energy") });
    const rows = [["Shortest Path in a Grid", "1200", "bfs", "solved"], ["Range Sum Queries", "1400", "graphs", "open"], ["Bracket Matching", "1000", "strings", "open"]];
    const head = `<div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>`;
    const body = rows.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join("");
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), `<div class="tl-table">${head}${body}</div>${SHAPE}`);
  },
  table: (optId) => {
    const TB = ["hairline","zebra","card-rows","sticky","borderless","matrix"];
    if (!TB.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    const page = tasksPage(acts).replace('<div class="tl-table">', `<div class="tl-table" data-tb="${optId}">`);
    return shellFrame("top", "--ppw:1024px", page);
  },
  "button-form": (optId) => {
    const BF = ["rect","pill","square","block","prompt","split","segmented"];
    if (!BF.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), bf: optId });
  },
  "statement-language": (optId) => {
    const OPT = ["on-statement", "in-header", "side-by-side", "address-only"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const TH = ["คุณได้รับตารางขนาด n แถวและ m คอลัมน์ แต่ละช่องว่างหรือถูกกั้น จงพิมพ์ความยาวของเส้นทางที่สั้นที่สุด", "บรรทัดแรกมีจำนวนเต็มสองจำนวน n และ m", "จำนวนเต็มหนึ่งจำนวน คือความยาวของเส้นทางที่สั้นที่สุด"];
    const EN = ["You are given a grid of n rows and m columns. Each cell is free or blocked. Print the length of the shortest path.", "The first line holds two integers, n and m.", "One integer, the length of the shortest path."];
    const block = (words, title) => `<section class="stm-s stm-article"><h2>${title}</h2><p>${words[0]}</p><h2>Input</h2><p>${words[1]}</p><h2>Output</h2><p>${words[2]}</p></section>`;
    const stmtSelect = `<select class="lng-sel" aria-label="Statement language"><option>English</option><option>ไทย</option></select>`;
    const pageSelect = `<select class="lng-sel" aria-label="Language"><option selected>English</option><option>ไทย</option></select>`;
    const heading = optId === "on-statement" ? `Statement <span class="stmt-lang">${stmtSelect}</span>` : "Statement";
    const statement = optId === "side-by-side"
      ? `<div class="stmt-pair">${block(TH, "· ไทย")}${block(EN, "· English")}</div>`
      : block(EN, heading);
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane"><div class="stm stm-mixed">${statement}</div></div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    let page = shellFrame("top", "--ppw:1024px", tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout));
    /* The page's own language control, and — only in the header option — one more for the statement. */
    page = page.replace("<span>ไทย / EN</span>", optId === "in-header" ? `<span class="stmt-headpair">${pageSelect}${stmtSelect}</span>` : pageSelect);
    return page;
  },
  "statement-layout": (optId) => {
    if (!["stacked","two-col","resizable-collapsible","tabs","outline","accordion"].includes(optId)) return taskPage({ energy: levelFor("energy") });
    const statement = `<section class="tpp-sec"><h2>Statement</h2><p>You are given a grid of <b>n</b> rows and <b>m</b> columns. Each cell is either free or blocked. Print the length of the shortest path from the top-left cell to the bottom-right, or −1 when none exists.</p></section>
      <section class="tpp-sec"><h2>Input</h2><p>The first line holds two integers, n and m. The next n lines hold the grid.</p></section>
      <section class="tpp-sec"><h2>Output</h2><p>One integer, the length of the shortest path.</p></section>`;
    const editor = `<div class="tpp-ed"><div class="tpp-ed-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><pre class="tpp-code">#include &lt;bits/stdc++.h&gt;
using namespace std;

int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}</pre><div class="tpp-io"><div><span>Input</span><pre>3 4
....
.#..
....</pre></div><div><span>Output</span><pre>5</pre></div></div></div>`;
    const BODY = {
      stacked: `<div class="tpp tpp-stacked">${statement}${editor}</div>`,
      "two-col": `<div class="tpp tpp-two"><div>${statement}</div>${editor}</div>`,
      "resizable-collapsible": `<div class="tpp tpp-two tpp-resize" data-split="remembered"><div class="tpp-pane">${statement}<button type="button" class="tpp-fold" data-probe="fold" aria-expanded="true">collapse</button></div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`,
      "resizable-collapsible-narrow": `<div class="tpp" data-split="remembered"><div class="tpp-pane">${statement}<button type="button" class="tpp-fold" data-probe="fold" aria-expanded="true">collapse</button></div><div class="tpp-stack-rule"><span></span></div>${editor}</div>`,
      tabs: `<div class="tpp"><div class="tpp-tabs"><span class="on">Statement</span><span>Editor</span></div>${statement}</div>`,
      outline: `<div class="tpp tpp-outline"><div><nav class="tpp-out"><span class="on">Statement</span><span>Input</span><span>Output</span></nav></div><div>${statement}</div>${editor}</div>`,
      accordion: `<div class="tpp"><details class="tpp-sec" open><summary>Statement</summary><p>You are given a grid of <b>n</b> rows and <b>m</b> columns…</p></details><details class="tpp-sec"><summary>Input</summary><p>The first line holds two integers.</p></details><details class="tpp-sec"><summary>Output</summary><p>One integer.</p></details>${editor}</div>`,
    }[optId];
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), BODY);
  },
  editor: (optId) => {
    const ED = ["follow-page", "minimal", "textarea", "focus", "diff"];
    if (!ED.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const code = `#include &lt;bits/stdc++.h&gt;
using namespace std;

int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  vector&lt;string&gt; g(n);
  for (auto &amp;row : g) cin &gt;&gt; row;
  return 0;
}`;
    const LIGHT = `<div class="edx edx-light"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><div class="edx-body"><ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol><pre class="edx-c">${code}</pre></div></div>`;
    const BODY = {
      "follow-page": `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><div class="edx-body"><ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol><pre class="edx-c">${code}</pre></div></div>`,
      minimal: `<div class="edx edx-min"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><pre class="edx-c">${code}</pre></div>`,
      textarea: `<div class="edx edx-ta"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><textarea class="edx-t" readonly>#include <bits/stdc++.h>
using namespace std;

int main() {
  int n, m; cin >> n >> m;
  return 0;
}</textarea></div>`,
      focus: `<div class="edx edx-focus"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Leave focus</span><span class="tl-btn primary">Submit</span></div><div class="edx-body"><ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol><pre class="edx-c">${code}</pre></div><p class="edx-hint">The editor takes the whole screen; the statement is one key away.</p></div>`,
      diff: `<div class="edx"><div class="edx-bar"><span>main.cpp · last submission beside it</span><span class="tl-btn">Run tests</span><span class="tl-btn primary">Submit</span></div><div class="edx-split"><pre class="edx-c edx-old">int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}</pre><pre class="edx-c edx-new">int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  vector&lt;string&gt; g(n);
  return 0;
}</pre></div></div>`,
    }[optId];
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}<button type="button" class="tpp-fold" aria-expanded="true">collapse</button></div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${BODY}</div></div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout);
  },
  limits: (optId) => {
    const LIM = ["header", "badges", "table", "tooltip", "inline"];
    if (!LIM.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const T = "1 s";
    const M = "256 MB";
    const PLACE = {
      header: `<div class="lim-header"><span class="lim-k">Limits</span><span>${T} · ${M}</span></div>`,
      badges: `<div class="lim-badges"><span class="lim-badge">time ${T}</span><span class="lim-badge">memory ${M}</span></div>`,
      table: `<table class="lim-table"><tr><th>Time limit</th><td>${T}</td></tr><tr><th>Memory limit</th><td>${M}</td></tr></table>`,
      tooltip: `<div class="lim-header"><span class="lim-k">Limits</span><button type="button" class="lim-info" title="time 1 s, memory 256 MB" aria-label="Show the limits">i</button><span class="lim-reveal">time ${T} · memory ${M}</span></div>`,
      inline: "",
    }[optId];
    const constraints = optId === "inline"
      ? `<p>1 ≤ n, m ≤ 1000. Time limit <b>${T}</b>, memory <b>${M}</b>.</p>`
      : "<p>1 ≤ n, m ≤ 1000.</p>";
    const statement = `<div class="stm stm-mixed">
      <section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path.</p></section>
      <section class="stm-s stm-spec"><h2>Constraints</h2><div>${constraints}${PLACE}</div></section>
    </div>`;
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout);
  },
  "sample-io": (optId) => {
    const IO = ["side", "stacked", "tabs-side-by-side-note", "copy", "collapsible"];
    if (!IO.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return samplePage(optId);
  },
  "sample-note": (optId) => {
    const NOTE = {
      "trace-the-example": "The grid has 3 rows and 4 columns. The path goes right, right, down, down, right: five moves, so the answer is 5.",
      "state-the-constraint": "This example has no blocked cell on the shortest path.",
      "hint-the-direction": "A breadth-first search from the top-left cell finds the shortest path; anything else is too slow.",
      none: "",
    };
    if (NOTE[optId] === undefined) return taskPage({ energy: levelFor("energy") });
    return samplePage("tabs-side-by-side-note", NOTE[optId]);
  },
  "submit-placement": (optId) => {
    const MOD = { "floating-shortcut": "one control at the corner of the editor, and Ctrl+Enter from anywhere in the pane" };
    if (!MOD[optId]) return taskPage({ energy: levelFor("energy") });
    const code = `#include &lt;bits/stdc++.h&gt;
using namespace std;

int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  vector&lt;string&gt; g(n);
  for (auto &amp;row : g) cin &gt;&gt; row;
  // bfs from (0, 0)
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const run = `<span class="tl-btn">Run tests</span>`;
    const submit = `<span class="tl-btn primary">Submit</span>`;
    const bar = (extra) => `<div class="edx-bar"><span>main.cpp</span>${run}${extra}</div>`;
    const BODY = `<div class="edx edx-follow" style="position:relative">${bar("")}<div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div>
      <span class="sp-fab">${submit}</span><p class="edx-hint">or press <kbd>Ctrl</kbd>+<kbd>Enter</kbd> anywhere in the editor</p></div>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${BODY}</div></div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout);
  },
  verdict: (optId) => {
    const CASE = [["1", "AC", "0.01", "4"], ["2", "WA", "0.02", "4"], ["3", "TLE", "2.00", "180"], ["4", "AC", "0.01", "4"], ["5", "AC", "0.01", "4"]];
    const pill = (v) => `<span class="vd-pill vd-${v.toLowerCase()}">${v}</span>`;
    const fails = CASE.filter(([, v]) => v !== "AC");
    const FAIL = `<div class="vd-first"><div class="vd-first-h"><span>Test ${fails[0][0]} · ${pill(fails[0][1])}</span><span>2 lines differ</span></div>
      <div class="vd-io"><div><span>expected</span><pre>5</pre></div><div><span>your output</span><pre>4</pre></div></div></div>`;
    const row = ([i, v, t, m]) => `<div class="vd-row"><span class="tl-dim">#${i}</span>${pill(v)}<span class="tl-dim">${t} s</span><span class="tl-dim">${m} MB</span></div>`;
    const list = (from = 0) => `<div class="vd-table">${CASE.slice(from).map(row).join("")}</div>`;
    /* The rows open where they sit; the failed one is open until it is closed, the rest stay shut. */
    const grow = ([i, v]) => (v === "AC" ? "" : `<div class="vd-grow"><div class="vd-io"><div><span>expected</span><pre>5</pre></div><div><span>your output</span><pre>4</pre></div></div></div>`);
    const openRow = (r) => `<details class="vd-det" data-test="${r[0]}"${r[1] !== "AC" ? " open" : ""}><summary>${`<span class="tl-dim">#${r[0]}</span>${pill(r[1])}<span class="tl-dim">${r[2]} s</span><span class="tl-dim">${r[3]} MB</span>`}</summary>${grow(r)}</details>`;
    const expanded = `<div class="vd-table vd-expand">${CASE.map(openRow).join("")}</div>`;
    const BODY = {
      "first-failure-then-numbered": `${FAIL}${list()}`,
      "numbered-expand-in-place": expanded,
      "first-failure-only": FAIL,
    }[optId];
    if (BODY === undefined) return taskPage({ energy: levelFor("energy") });
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked.</p></section></div>`;
    const pane = `<div class="vd-pane"><div class="vd-result" role="status" aria-live="polite"><p class="vd-sub">Subtask 1 · announced in the statement · 20 points</p>${BODY}</div></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}${pane}</div></div>`;
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`, recordedTopicColumn(""), layout);
  },
  difficulty: (optId) => {
    const mark = (v) => {
      const n = Number(v);
      switch (optId) {
        case "number": return `<span class="df">${n}</span>`;
        case "number-rung": return `<span class="df df-rung">${"■".repeat(Math.max(1, Math.round((n - 800) / 400)))}</span> <span class="df">${n}</span>`;
        /* The stored value is the integer; the band shows only as squares, so the column compares at a glance. */
        case "number-dots-band": return `<span class="df df-dots">${[0,1,2,3].map((i) => `<i class="${n >= 800 + (i + 1) * 350 ? "on" : ""}"></i>`).join("")}</span>`;
        case "rung": return `<span class="df df-rung">${"■".repeat(Math.max(1, Math.round((n - 800) / 400)))}</span>`;
        case "dots": return `<span class="df df-dots">${[0,1,2,3].map((i) => `<i class="${n >= 800 + (i + 1) * 350 ? "on" : ""}"></i>`).join("")}</span>`;
        case "bar": return `<span class="df df-bar"><i style="width:${Math.min(100, (n - 700) / 15)}%"></i></span>`;
        case "word": return `<span class="df df-word">${n < 1100 ? "easy" : n < 1500 ? "moderate" : n < 1900 ? "hard" : "brutal"}</span>`;
        case "number-colour": return `<span class="df df-colour" data-h="${n}">${n}</span>`;
        default: return `<span class="df">${n}</span>`;
      }
    };
    if (!["number","number-rung","rung","dots","bar","word","number-colour","number-dots-band"].includes(optId)) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    let page = tasksPage(acts);
    page = page.replace(/<span class="tl-dim">(\d{3,4})<\/span>/g, (_m, v) => `<span class="tl-dim">${mark(v)}</span>`);
    return shellFrame("top", "--ppw:1024px", page);
  },
  "topic-chooser": (optId) => {
    if (optId !== "tokens-above-filtered-list") return tasksPage("");
    const acts = `<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span><span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    return tasksPage(acts);
  },
  /* The topic chooser sits beside the selection styles, not instead of them: one decision asks how a
   * chosen topic is found, the other asks how a choice is drawn. */
  selection: (optId) => {
    const rows = ["bfs", "graphs", "dynamic programming", "geometry"];
    const ITEM = {
      native: (t, on) => `<label class="sl-native"><input type="checkbox" ${on ? "checked" : ""} readonly><span>${t}</span></label>`,
      custom: (t, on) => `<label class="sl-custom"><span class="sl-box ${on ? "on" : ""}">${on ? "✓" : ""}</span><span>${t}</span></label>`,
      switch: (t, on) => `<label class="sl-switch"><span class="sl-track ${on ? "on" : ""}"><i></i></span><span>${t}</span></label>`,
      "radio-cards": (t, on) => `<label class="sl-card ${on ? "on" : ""}"><span>${t}</span></label>`,
      segmented: (t, on) => `<span class="sl-seg ${on ? "on" : ""}">${on ? "✓ " : ""}${t}</span>`,
      chips: (t, on) => `<span class="sl-chip ${on ? "on" : ""}">${on ? "✓ " : ""}${t}</span>`,
    }[optId];
    if (!ITEM) return taskPage({ energy: levelFor("energy") });
    const list = rows.map((t, i) => ITEM(t, i < 2)).join("");
    const wrap = optId === "segmented" || optId === "chips" ? `<div class="sl-wrap">${list}</div>` : `<div class="sl-list">${list}</div>`;
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    return shellFrame("top", "--ppw:1024px", controlColumn(wrap, acts));
  },
  input: (optId) => {
    const FIELD = {
      outline: `<label class="in-f"><span class="in-l">Search tasks</span><input class="in-i in-outline" value="shortest path" readonly></label>`,
      underline: `<label class="in-f"><span class="in-l">Search tasks</span><input class="in-i in-underline" value="shortest path" readonly></label>`,
      filled: `<label class="in-f"><span class="in-l">Search tasks</span><input class="in-i in-filled" value="shortest path" readonly></label>`,
      floating: `<label class="in-f in-float"><input class="in-i in-outline" value="shortest path" readonly><span class="in-l">Search tasks</span></label>`,
      inline: `<div class="in-row"><span class="in-l">Search tasks</span><input class="in-i in-outline in-short" value="shortest path" readonly></div>`,
      "prompt-rule": `<div class="in-prompt"><span class="in-caret">›</span><input class="in-i in-bare" value="shortest path" readonly></div>`,
      "prompt-box": `<div class="in-prompt in-prompt-box"><span class="in-caret">›</span><input class="in-i in-bare" value="shortest path" readonly></div>`,
      "prompt-labelled": `<label class="in-f"><span class="in-l">Search tasks</span><div class="in-prompt"><span class="in-caret">›</span><input class="in-i in-bare" value="shortest path" readonly></div></label>`,
      "prompt-placeholder-chevron": `<div class="in-prompt in-prompt-ph"><span class="in-caret" aria-hidden="true">›</span><input class="in-i in-bare" value="" placeholder="Search tasks" readonly></div>`,
      "prompt-placeholder-shell": `<div class="in-prompt in-prompt-ph"><span class="in-caret" aria-hidden="true">$</span><input class="in-i in-bare" value="" placeholder="Search tasks" readonly></div>`,
      "prompt-placeholder-heavy": `<div class="in-prompt in-prompt-ph"><span class="in-caret" aria-hidden="true">❯</span><input class="in-i in-bare" value="" placeholder="Search tasks" readonly></div>`,
      "prompt-placeholder-solid": `<div class="in-prompt in-prompt-ph"><span class="in-caret" aria-hidden="true">▸</span><input class="in-i in-bare" value="" placeholder="Search tasks" readonly></div>`,
      "prompt-placeholder-double": `<div class="in-prompt in-prompt-ph"><span class="in-caret" aria-hidden="true">❯ ❯</span><input class="in-i in-bare" value="" placeholder="Search tasks" readonly></div>`,
      segmented: `<div class="in-seg"><span>Name</span><span class="on">Topic</span><span>Difficulty</span></div><input class="in-i in-outline" value="shortest path" readonly>`,
    }[optId];
    if (!FIELD) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    return shellFrame("top", "--ppw:1024px", controlColumn(`<div class="tk-bar tk-bar-field">${FIELD}</div>`, acts));
  },
  error: (optId) => {
    const MSG = "The task bank could not load. The server answered 503.";
    const BODY = {
      inline: `<div class="er-inline er-inline-mark">${MSG} <span class="tl-btn">Retry</span></div>`,
      summary: `<div class="er-summary"><b>2 problems</b><span>${MSG}</span><span>The topic filter could not be read.</span></div>`,
      "inline-summary": `<div class="er-summary"><b>1 problem</b><span>${MSG}</span></div><div class="er-inline">${MSG} <span class="tl-btn">Retry</span></div>`,
      banner: `<div class="er-banner">${MSG} <span class="tl-btn">Retry</span></div>`,
      toast: `<div class="er-toast">${MSG} <span class="tl-btn">Retry</span></div>`,
      modal: `<div class="er-modal"><div class="er-modal-box"><b>Could not load</b><span>${MSG}</span><span class="tl-btn primary">Retry</span><span class="tl-btn">Close</span></div></div>`,
      page: `<div class="er-page"><b>503</b><span>${MSG}</span><span class="tl-btn primary">Retry</span></div>`,
      "page-tui": ERROR_TERMINAL,
    }[optId];
    if (!BODY) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    return tasksPage(acts, `<span class="tl-h">Topics</span><div class="tk-field"><div class="tk-bar"><span class="tk-t">bfs<span class="tk-x" role="button">×</span></span><span class="tk-t">graphs<span class="tk-x" role="button">×</span></span><input class="tk-i" placeholder="Filter topics" readonly></div></div>`, BODY);
  },
  "error-mark": (optId) => {
    const MARK = {
      plain: "",
      box: "er-inline-box",
      fill: "er-inline-fill",
      "rule-top": "er-inline-rule",
      "rule-left": "er-inline-mark",
      icon: "er-inline-icon",
    }[optId];
    if (MARK === undefined) return taskPage({ energy: levelFor("energy") });
    const msg = "The task bank could not load. The server answered 503.";
    return tasksPage(`<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span><span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`,
      recordedTopicColumn(""),
      `<div class="er-inline ${MARK}">${msg} <span class="tl-btn">Retry</span></div>`);
  },
  loading: (optId) => {
    const BODY = {
      instant: `<span class="tl-empty">Nothing to wait for: the bank renders with its rows on first paint.</span>`,
      spinner: `<div class="ld-box"><span class="ld-spin"></span><span>Loading tasks…</span></div>`,
      skeleton: `<div class="ld-skel">${[0, 1, 2, 3].map(() => "<span></span>").join("")}</div>`,
      bar: `<div class="ld-box"><span class="ld-bar"><i></i></span><span>Loading tasks…</span></div>`,
      text: `<div class="ld-box"><span>Loading tasks…</span></div>`,
      optimistic: `<div class="tl-table"><div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>` +
        `<div class="tl-row"><span>Shortest Path in a Grid</span><span class="tl-dim">1200</span><span class="tl-dim">bfs</span><span class="tl-dim">solved</span></div>` +
        `<div class="tl-row ld-ghost"><span>…</span><span class="tl-dim">…</span><span class="tl-dim">…</span><span class="tl-dim">…</span></div>` +
        `<div class="tl-row ld-ghost"><span>…</span><span class="tl-dim">…</span><span class="tl-dim">…</span><span class="tl-dim">…</span></div></div>`,
    }[optId];
    if (!BODY) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    return tasksPage(acts, `<span class="tl-h">Topics</span><div class="tk-field"><div class="tk-bar"><span class="tk-t">bfs<span class="tk-x" role="button">×</span></span><span class="tk-t">graphs<span class="tk-x" role="button">×</span></span><input class="tk-i" placeholder="Filter topics" readonly></div></div>`, BODY);
  },
  empty: (optId) => {
    const ICON = `<span class="tl-empty-icon">◌</span>`;
    const BODY = {
      sentence: `<span>No tasks match these filters.</span>`,
      "sentence-cta": `<span>No tasks match these filters.</span><span class="tl-btn">Clear filters</span>`,
      suggestion: `<span>No tasks match. The nearest topic with tasks is <b>bfs</b>.</span><span class="tl-btn">Show bfs</span>`,
      icon: `${ICON}<span>No tasks match these filters.</span>`,
      illustration: `<span class="tl-empty-art"></span><span>No tasks match these filters.</span>`,
    }[optId];
    if (!BODY) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    const page = tasksPage(acts).replace(
      /<main class="tl-main">.*<\/main>/s,
      `<main class="tl-main"><h1 class="hm-h">Tasks</h1><div class="tl-empty">${BODY}</div></main>`,
    );
    return shellFrame("top", "--ppw:1024px", page);
  },
  "button-prominence": (optId) => {
    const BTN = ["solid", "tonal", "outline", "ghost", "link", "underline", "icon"];
    if (!BTN.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), btn: optId });
  },
  texture: (optId) => {
    const TEX = ["none", "noise", "grid", "dots", "scanlines", "paper", "gradient", "rules", "illustration"];
    if (!TEX.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), tex: optId });
  },
  elevation: (optId) => {
    const ELEV = ["hairline", "thick", "tone", "soft", "layered", "hard", "inset", "glow"];
    if (!ELEV.includes(optId)) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), elev: optId, paragraph: STATEMENT });
  },
  print: (optId) => {
    const MODE = { sheet: "sheet", page: "page", none: "none", route: "sheet" }[optId];
    if (!MODE) return taskPage({ energy: levelFor("energy") });
    const html = taskPage({ energy: levelFor("energy"), printMode: MODE, paragraph: STATEMENT });
    /* A route is not a second sheet: it is the same sheet served with the running footer that print
     * routes carry, which is the only thing that differs and the only thing a page can show. */
    if (optId !== "route") return html;
    return html.replace(/<div class="pp-body">/, `<div class="pp-body"><div class="pp-route">/task/42/print · served as a sheet, not the editor</div>`);
  },
  breakpoint: (optId) => {
    const CLS = {
      "720-tabs": "sh-col-720-tabs",
      "720-stack": "sh-col-720-stack",
      "900-stack": "sh-col-900-stack",
      "600-tabs": "sh-col-600-tabs",
      "container": "sh-col-container",
    }[optId];
    if (!CLS) return taskPage({ energy: levelFor("energy") });
    const tabs = `<div class="sh-tabs"><span class="on">Statement</span><span>Editor</span></div>`;
    const frame = shellFrame("split", "--ppw:1024px", undefined, undefined, tabs);
    return frame.replace('class="sh sh-split"', `class="sh sh-split ${CLS}"`);
  },
  radius: (optId) => {
    const d = demoFor("radius", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), radius: optId });
  },
  spacing: (optId) => {
    if (!demoFor("spacing", optId)) return taskPage({ energy: levelFor("energy") });
    const SPACE = {
      "4": { gap: "12px", pad: "16px" },
      "6": { gap: "18px", pad: "24px" },
      "8": { gap: "24px", pad: "32px" },
      hybrid: { gap: "16px", pad: "24px" },
      fluid: { gap: "clamp(10px, 0.6vw + 8px, 20px)", pad: "clamp(14px, 1vw + 10px, 28px)" },
    }[optId];
    if (!SPACE) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), space: SPACE, paragraph: STATEMENT });
  },
  "task-list": (optId) => {
    if (!demoFor("task-list", optId)) return taskPage({ energy: levelFor("energy") });
    const acts = `<span class="tl-h">Get a task</span>
      <span class="tl-btn primary">Random task <span class="tl-cost">−5 ◈</span></span>
      <span class="tl-btn">New task <span class="tl-cost">−20 ◈</span></span>`;
    const side = `<aside class="tl-side">
      <span class="tl-h">Topics</span>
      <span class="tl-topic"><span class="tl-box on">✓</span>bfs</span>
      <span class="tl-topic"><span class="tl-box on">✓</span>graphs</span>
      <span class="tl-topic"><span class="tl-box"></span>dynamic programming</span>
      <span class="tl-topic"><span class="tl-box"></span>geometry</span>
      <span class="tl-topic"><span class="tl-box"></span>strings</span>
      ${acts}
    </aside>`;
    const rows = [["Shortest Path in a Grid","1200","bfs","solved"],["Range Sum Queries","1400","graphs","open"],["Bracket Matching","900","strings","open"],["Area of a Polygon","1600","geometry","locked"]];
    const MAIN = {
      rows: `` +
        rows.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join(""),
      table: `<div class="tl-table"><div class="tl-row head"><span>Task</span><span>Difficulty</span><span>Topic</span><span>State</span></div>` +
        rows.map((r) => `<div class="tl-row"><span>${r[0]}</span><span class="tl-dim">${r[1]}</span><span class="tl-dim">${r[2]}</span><span class="tl-dim">${r[3]}</span></div>`).join("") + `</div>`,
      cards: `<div class="tl-cards">${rows.map((r) => `<div class="tl-card"><b>${r[0]}</b><span class="tl-dim">${r[1]} · ${r[2]} · ${r[3]}</span></div>`).join("")}</div>`,
      index: `<div class="tl-index">${rows.map((r) => `<div><span>${r[0]}</span><span class="tl-dim">${r[1]} · ${r[2]}</span></div>`).join("")}</div>`,
      kanban: `<div class="tl-kan">${["Stage 1","Stage 2","Stage 3"].map((st, i) => `<div class="tl-col"><b>${st}</b>${rows.filter((_, j) => j % 3 === i).map((r) => `<span class="tl-chip">${r[0]}</span>`).join("")}</div>`).join("")}</div>`,
      tree: `<div class="tl-tree">${["graphs","geometry"].map((t) => `<div class="tl-branch"><b>${t}</b>${rows.filter((r) => r[2] === t).map((r) => `<span>${r[0]} <span class="tl-dim">${r[1]}</span></span>`).join("")}</div>`).join("")}</div>`,
    }[optId];
    const page = `<div class="pp"><div class="tl">${side}<main class="tl-main"><h1 class="hm-h">Tasks</h1>${MAIN}</main></div></div>`;
    return shellFrame("top", "--ppw:1024px", page);
  },
  home: (optId) => {
    const head = `<h1 class="hm-h">Curriculum</h1><p class="hm-lede">Two routes through one bank: the USACO ladder and the IOI path.</p>`;
    const map = `<div class="hm-tracks">
      <div class="hm-track"><b>USACO ladder</b><div class="hm-stages"><span class="hm-stage done">1 · Basics</span><span class="hm-stage done">2 · Graphs</span><span class="hm-stage">3 · DP</span><span class="hm-stage">4 · Geometry</span></div></div>
      <div class="hm-track"><b>IOI path</b><div class="hm-stages"><span class="hm-stage done">1 · Data structures</span><span class="hm-stage">2 · Trees</span><span class="hm-stage">3 · Flows</span></div></div>
    </div>`;
    const cont = `<div class="hm-card hm-continue"><span class="hm-tag">Next up</span><span class="hm-title">Shortest Path in a Grid</span><span class="hm-meta"><span>1200</span><span>bfs</span><span class="pp-lim">1 s · 256 MB</span></span><span class="hm-cta">Start</span></div>`;
    const stats = `<div class="hm-stats"><div class="hm-stat"><b>37</b><span>solved</span></div><div class="hm-stat"><b>4</b><span>in progress</span></div><div class="hm-stat"><b>6</b><span>day streak</span></div></div>`;
    const hero = `<div class="hm-hero"><b>Learn competitive programming, one task at a time.</b><span class="hm-cta">Start the ladder</span></div>`;
    const daily = `<div class="hm-card hm-continue"><span class="hm-tag">Daily challenge</span><span class="hm-title">Range Sum Queries</span><span class="hm-meta"><span>stage 2</span><span>resets in 7 h</span></span><span class="hm-cta">Open</span></div>`;
    const search = `<div class="hm-bar"><span class="hm-input">Search tasks by name or topic…</span></div>
      <div class="hm-row"><span>Shortest Path in a Grid</span><span class="hm-dim">1200</span><span class="hm-dim">bfs</span></div>
      <div class="hm-row"><span>Range Sum Queries</span><span class="hm-dim">1400</span><span class="hm-dim">segment tree</span></div>
      <div class="hm-row"><span>Bracket Matching</span><span class="hm-dim">900</span><span class="hm-dim">stack</span></div>`;
    const BODY = {
      map: head + map,
      continue: head + cont,
      "map-continue": head + cont + map,
      dashboard: head + stats + map,
      hero: hero,
      daily: head + daily + map,
      "search-first": head + search,
    }[optId];
    if (!BODY) return taskPage({ energy: levelFor("energy") });
    return shellFrame("top", "--ppw:1024px", `<div class="pp"><div class="hm">${BODY}</div></div>`);
  },
  "header-info": (optId) => {
    const right = (search, account) =>
      `${search ? '<span class="sh-search">Search or ⌘K</span>' : ""}<span class="sh-spacer"></span><span>ไทย / EN</span>${account ? '<span class="sh-account">A</span>' : ""}`;
    const icon = (glyph, label) => `<span class="sh-ico"><span class="sh-ico-g">${glyph}</span>${label}</span>`;
    const BAR = {
      "set-route": `<div class="sh-bar"><b>CMS Learn</b>${icon("▤", "Tasks")}${icon("◫", "Topics")}${icon("⌸", "Tracks")}${right(true, true)}</div>`,
      "set-lean": `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span>${right(true, true)}</div>`,
      "set-classic": `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Progress</span>${right(false, true)}</div>`,
      "set-links-search": `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Progress</span><span class="sh-spacer"></span><span class="sh-search">Search or ⌘K</span><span class="sh-lang">ไทย</span><span class="sh-account">A</span></div>`,
      "set-minimal": `<div class="sh-bar"><b>CMS Learn</b>${right(false, true)}</div>`,
    };
    if (!BAR[optId]) return taskPage({ energy: levelFor("energy") });
    return shellFrame("split", "--ppw:1024px", undefined, BAR[optId]);
  },
  "nav-ia": (optId) => {
    const right = '<span class="sh-spacer"></span><span>ไทย / EN</span><span>Sign in</span>';
    const BAR = {
      /* The third link is Progress, which is what the header decision records and what the
       * header-info preview draws: two previews of one bar may not disagree. */
      three: `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Progress</span>${right}</div>`,
      five: `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum</span><span>Tasks</span><span>Progress</span><span>Hints</span><span>Profile</span>${right}</div>`,
      search: `<div class="sh-bar"><b>CMS Learn</b><span class="sh-search">Search tasks…</span>${right}</div>`,
      hub: `<div class="sh-bar"><b>CMS Learn</b><span>Home</span>${right}</div>`,
      breadcrumb: `<div class="sh-bar"><b>CMS Learn</b><span>Curriculum › Stage 2 › TOI-Zero</span>${right}</div>`,
      palette: `<div class="sh-bar"><b>CMS Learn</b><span class="sh-search">Jump to… ⌘K</span>${right}</div>`,
      sidebar: `<div class="sh-bar"><b>CMS Learn</b>${right}</div>`,
    };
    if (!BAR[optId]) return taskPage({ energy: levelFor("energy") });
    const frame = shellFrame("split", "--ppw:1024px", undefined, BAR[optId]);
    if (optId !== "sidebar") return frame;
    return frame.replace('<div class="sh-body">', `<div class="sh-body" style="grid-template-columns:190px minmax(0,1fr) 430px">${'<aside class="sh-side"><b>Curriculum</b><span>1 · Basics</span><span>2 · Graphs</span><span>3 · DP</span><span>4 · Geometry</span></aside>'}`);
  },
  density: (optId) => {
    if (!demoFor("density", optId)) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), density: optId, paragraph: STATEMENT });
  },
  grid: (optId) => {
    const d = demoFor("grid", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const layout = { single: "single", "12": "12", "8pt": "8pt", editorial: "editorial" }[optId];
    const line = "rgba(16,185,129,.34)";
    const guides = {
      single: `repeating-linear-gradient(90deg, ${line} 0 1px, transparent 1px 100%)`,
      "12": `repeating-linear-gradient(90deg, ${line} 0 1px, transparent 1px calc(100% / 12))`,
      cards: `repeating-linear-gradient(90deg, ${line} 0 1px, transparent 1px calc(100% / 3))`,
      masonry: `repeating-linear-gradient(90deg, ${line} 0 1px, transparent 1px calc(100% / 4))`,
    }[optId];
    if (!layout) {
      const frame = shellFrame("split", "--ppw:1024px");
      return guides ? frame.replace('class="sh-main"', `class="sh-main" style="--guide:${guides}"`) : frame;
    }
    const page = taskPage({ energy: levelFor("energy"), grid: layout });
    return shellFrame("split", "--ppw:1024px", page);
  },
  width: (optId) => {
    const d = demoFor("width", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    if (optId === "fluid") {
      return shellFrame("split", "--ppw:none", taskPage({ energy: levelFor("energy"), measure: "70ch" }));
    }
    return shellFrame("split", `--ppw:${Number(optId)}px`);
  },
  "code-face": (optId) => {
    const STYLE = { same: "same", smaller: "smaller", distinct: "distinct", "block-only": "block" };
    const style = STYLE[optId];
    if (!style) return taskPage({ energy: levelFor("energy") });
    return taskPage({ energy: levelFor("energy"), codeStyle: style, paragraph: STATEMENT });
  },
  numerals: (optId) => {
    const d = demoFor("numerals", optId);
    if (!d) return taskPage({ energy: levelFor("energy") });
    const rows = [
      ["Test", "Time", "Memory", "Score"],
      ["24", "0.04 s", "12 MB", "100"],
      ["100", "1.20 s", "256 MB", "88"],
      ["7", "0.00 s", "4 MB", "100"],
    ];
    const digits = d.family === "inherit" ? "" : `font-family:${d.family};`;
    const table = `<div class="num-strip" style="${digits}font-variant-numeric:${d.variant}"><div class="num-table">${rows
      .map((r, i) => `<div class="num-row${i === 0 ? " head" : ""}">${r.map((cell) => `<span class="pp-num">${cell}</span>`).join("")}</div>`)
      .join("")}</div></div>`;
    return taskPage({ energy: levelFor("energy"), num: d.variant, extraBody: table });
  },
  "colour-hierarchy": (optId) => channels("colour-hierarchy", optId),
  hierarchy: (optId) => channels("hierarchy", optId),
  "light-set": (optId) => {
    const OPT = ["deepened", "second-hue", "ink-actions", "warm-paper"];
    if (!OPT.includes(optId)) return taskPage({ energy: levelFor("energy") });
    const LIGHT = demoFor("light-set", optId) && demoFor("light-set", optId).light;
    if (!LIGHT) return taskPage({ energy: levelFor("energy") });
    const code = `int main() {
  int n, m; cin &gt;&gt; n &gt;&gt; m;
  return 0;
}`;
    const lines = `<ol class="edx-n">${code.split("\n").map((_, i) => `<li>${i + 1}</li>`).join("")}</ol>`;
    const editor = `<div class="edx edx-follow"><div class="edx-bar"><span>main.cpp</span><span class="tl-btn">Run tests</span></div><div class="edx-body">${lines}<pre class="edx-c">${code}</pre></div></div>`;
    const mark = (state, hex) => `<span class="lite-mark" style="--mk:${hex}">${state}</span>`;
    const statement = `<div class="stm stm-mixed"><section class="stm-s stm-article"><h2>Statement</h2><p>You are given a grid of n rows and m columns. Each cell is either free or blocked. Print the length of the shortest path.</p></section>
      <section class="stm-s stm-spec"><h2>Verdict</h2><p>${mark("AC", LIGHT.status[0])} ${mark("TLE", LIGHT.status[1])} ${mark("WA", LIGHT.status[2])} ${mark("MLE", LIGHT.status[3])}</p></section></div>`;
    const layout = `<div class="tpp tpp-two tpp-resize"><div class="tpp-pane">${statement}</div><div class="tpp-grip" role="separator" aria-orientation="vertical" aria-label="Resize the panes"><span></span></div><div class="tpp-pane">${editor}</div></div>`;
    const ACTS = `<span class="tl-h">Get a task</span><span class="tl-btn primary">Random task</span>`;
    const page = tasksPage(ACTS, "", layout);
    const vars = `--pp-bg:${LIGHT.bg};--pp-ink:${LIGHT.ink};--acc:${LIGHT.acc};--accent:${LIGHT.acc};--accent-ink:${LIGHT.inkOn}`;
    return page.replace('<div class="pp"', `<div class="pp lite" data-lite="${optId}" style="${vars}"`);
  },
  theme: (optId) => taskPage({ energy: levelFor("energy"), themeId: optId }) + themeCases(optId),
  status: (optId) => {
    const d = demoFor("status", optId);
    const colors = d && d.colors;
    const glyph = optId === "dual";
    return taskPage({ energy: levelFor("energy"), status: colors, statusId: optId, glyph }) + statusCases(colors, glyph);
  },
  voice: (optId) => taskPage({
    energy: levelFor("energy"),
    voice: optId,
    lang: optId === "formal-th" ? "th" : optId === "bilingual-mirror" ? "th+en" : "en",
  }) + voiceCases(optId, levelFor("energy")),
};
const previewable = (d) => typeof APPLY[d.id] === "function";

/* The record answers every decision but the one on screen. A preview drawn any other way carries the
 * shipped page into a comparison the operator has already settled. */
function settledAnswer(dimId, answersRecord) {
  if (dimId === CURRENT_DIM || !answersRecord[dimId] || !answersRecord[dimId].sel) return "";
  return answersRecord[dimId].sel[0] || "";
}

function viewFor(d, optId, optIds) {
  if (!previewable(d) || (!optId && !(optIds && optIds.length))) return taskPage({ energy: levelFor("energy") });
  return APPLY[d.id](optId, optIds || (optId ? [optId] : []));
}


const strip = document.getElementById("strip");
const stage = document.getElementById("stage");

/* A script tag inside an assigned innerHTML never runs, so the motion cycle is started here, after the
 * page is on screen. */
function startPendingMotion() {
  const pending = window.MOTION_PENDING;
  if (!pending) return;
  window.MOTION_PENDING = null;
  motionRun(pending.level);
}

function startPendingFocus() {
  const optId = window.FOCUS_PENDING;
  if (!optId) return;
  window.FOCUS_PENDING = null;
  const pages = document.querySelectorAll("#stage .pp");
  const page = pages[pages.length - 1];
  const target = page && page.querySelector(".fo-target");
  if (!target) return;
  target.focus({ focusVisible: true });
}

function startPendingProgress() {
  const optId = window.PROGRESS_PENDING;
  if (!optId) return;
  window.PROGRESS_PENDING = null;
  progressCycle(optId);
}

function startPendingTiming() {
  const timing = window.TIMING_PENDING;
  if (!timing) return;
  window.TIMING_PENDING = null;
  timingRun(timing);
}

function render() {
  const d = DIMS[position - 1];
  const recorded = window.RECORDED_ANSWERS || {};
  for (const [id, sel] of Object.entries(recorded)) {
    /* An entry that holds no choice is not an answer: treating it as one left the first click on a
     * recorded decision toggling an empty slot, so the page drew today's product instead. */
    if (!Array.isArray(sel) || !sel.length) continue;
    const held = answers[id];
    const hasChoice = held && (held.sel || []).length > 0;
    if (!hasChoice) answers[id] = { sel: [...sel], own: "" };
  }
  const a = answerFor(d.id);
  const chosen = a.sel[0] || "";
  CURRENT_DIM = d.id;
  document.title = `${d.title} · cms-learn preview`;

  strip.innerHTML = `<div class="strip-head">
      <span class="strip-pos">${esc(d.layerTitle)} · ${position} / ${DIMS.length}</span>
      <h2>${esc(d.title)}</h2>
      <p>${esc(d.question)}</p>
    </div>
    <div class="chips" role="group" aria-label="${esc(d.title)}">
      ${d.options.map((o) => `<button type="button" class="chip" data-opt="${esc(o.id)}"
        aria-pressed="${(answers[d.id] && answers[d.id].sel || []).includes(o.id)}" title="${esc(o.desc)}">${esc(o.name)}</button>`).join("")}
    </div>
    ${whyLine(d, chosen)}
    ${tokenEffect(d, chosen)}
    <div class="own"><label class="own-l">Or write your own answer
      <input class="own-i" type="text" value="${esc((answers[d.id] && answers[d.id].own) || "")}"
        placeholder="Free text — typing here replaces the choice above"></label></div>
    <div class="strip-note">${previewable(d)
      ? (chosen || (answers[d.id] && answers[d.id].own) ? "" : "Nothing chosen yet — the page shows the product as it is today.")
      : "No live preview for this decision yet; the page below is today's product."}</div>`;

  document.body.toggleAttribute("data-wide", ["shell", "width", "grid", "density"].includes(d.id));
  stage.innerHTML = viewFor(d, chosen, (answers[d.id] && answers[d.id].sel) || []);
  startPendingMotion();
  startPendingTiming();
  startPendingProgress();
  startPendingFocus();
  if (d.id === "shell" && chosen === "split") {
    const editor = stage.querySelector(".sh-main .pp-ed");
    const pane = stage.querySelector(".sh-pane-right");
    if (editor && pane) pane.appendChild(editor);
  }
  stage.setAttribute("data-dim", d.id);
}

/* Free text is always available: an option list is a hypothesis about the answer, and the answer
 * may be none of them. Typing clears the chips so the record holds one answer, not two. */
strip.addEventListener("input", (e) => {
  const input = e.target.closest(".own-i");
  if (!input) return;
  const d = DIMS[position - 1];
  const a = answerFor(d.id);
  a.own = input.value;
  if (a.own.trim()) a.sel = [];
  save();
  stage.innerHTML = viewFor(d, a.sel[0] || "", a.sel);
  stage.setAttribute("data-dim", d.id);
  strip.querySelectorAll(".chip").forEach((c) => c.setAttribute("aria-pressed", "false"));
});

strip.addEventListener("click", (e) => {
  const chip = e.target.closest(".chip");
  if (!chip) return;
  const d = DIMS[position - 1];
  const a = answerFor(d.id);
  const id = chip.dataset.opt;
  /* A fields decision answers with a set: clicking a second option must add it, not replace the
   * first. Single-choice dimensions keep the replace-and-untoggle behaviour. */
  if (d.mode === "multi") {
    a.sel = a.sel.includes(id) ? a.sel.filter((x) => x !== id) : [...a.sel, id];
  } else {
    a.sel = a.sel.length === 1 && a.sel[0] === id ? [] : [id];
  }
  if (a.sel.length) a.own = "";
  save();
  render();
});

function esc(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}

async function start() {
  try {
    const res = await fetch("/current", { cache: "no-store" });
    const n = Number((await res.text()).trim());
    if (Number.isInteger(n) && n >= 1 && n <= DIMS.length) position = n;
  } catch (_) {
    const open = DIMS.findIndex((d) => !isDecided(d));
    position = open === -1 ? 1 : open + 1;
  }
  // Decisions already taken in the conversation are published here; a click in this browser wins.
  try {
    const res = await fetch("/answers", { cache: "no-store" });
    const decided = await res.json();
    Object.entries(decided).forEach(([id, sel]) => {
      if (!answers[id] || !answers[id].sel.length) answers[id] = { sel, own: "" };
    });
  } catch (_) { /* the page still works standalone */ }
  render();
}

start();
