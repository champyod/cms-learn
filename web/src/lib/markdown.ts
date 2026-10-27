// Statement markdown — a closed subset with one renderer.
//
// A statement is our own gated content, not arbitrary user text, so it uses a deliberately small
// subset: level-1/2 headings, paragraphs, fenced code blocks, `-` lists and inline code. Two things
// follow from that and are the reason this file exists instead of a markdown library:
//
//  1. Detection and rendering are the same pass. The content gate refuses a statement that uses a
//     construct outside the subset, and the page renders with the same parser, so a construct cannot
//     be accepted by one and silently dropped by the other. Silent loss is the failure mode that
//     matters here: a statement that loses its table still looks like a statement.
//  2. Nothing is emitted as raw HTML. Every character of the source is escaped before any tag is
//     added, and inline code is the only markup the corpus can produce, so there is no HTML surface
//     to sanitise.
//
// A library was rejected for the same reason it would be convenient: it is a new dependency with a
// parser surface many times this size, and it accepts constructs the corpus never uses — which turns
// "unsupported" into "rendered some other way" instead of a gate failure.
export interface MarkdownProblem {
  /** 1-based line number in the statement source. */
  line: number;
  construct: string;
}

export class UnsupportedMarkdown extends Error {
  readonly problems: MarkdownProblem[];

  constructor(where: string, problems: MarkdownProblem[]) {
    const detail = problems.map((problem) => `line ${problem.line}: ${problem.construct}`).join("; ");
    super(`${where}: statement uses markdown outside the supported subset — ${detail}`);
    this.name = "UnsupportedMarkdown";
    this.problems = problems;
  }
}

const FENCE = "```";

const escapeHtml = (text: string): string =>
  text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");

/** Inline code is the only inline markup: everything else in a line is literal text, escaped. */
const inline = (text: string): string => {
  let html = "";
  let cursor = 0;
  const span = /`([^`]+)`/g;
  let match = span.exec(text);
  while (match !== null) {
    html += escapeHtml(text.slice(cursor, match.index));
    html += `<code>${escapeHtml(match[1] ?? "")}</code>`;
    cursor = match.index + match[0].length;
    match = span.exec(text);
  }
  return html + escapeHtml(text.slice(cursor));
};

/** Inline constructs are checked with code spans removed, so `a_b` and `a|b` inside code stay legal. */
const proseOnly = (line: string): string => line.replace(/`[^`]*`/g, "");

const INLINE_PROBES: ReadonlyArray<{ pattern: RegExp; construct: string }> = [
  { pattern: /!\[/, construct: "image — the subset has no images" },
  { pattern: /\[[^\]]*\]\(/, construct: "link — the subset has no links" },
  { pattern: /\*\*|__/, construct: "bold — emphasis is weight in the design, not markdown" },
  { pattern: /(^|[\s(])_[^_\s][^_]*_/, construct: "italic — no italic synthesis; use the accent or weight" },
  { pattern: /<[A-Za-z/!]/, construct: "raw HTML — the subset emits no HTML" },
  { pattern: /\\[`*_{}[\]()#+\-.!]/, construct: "backslash escape — the subset has none" },
];

/** Constructs that start a block the subset does not model. They still render as text, but loudly. */
function lineProblems(line: string): MarkdownProblem[] {
  const problems: MarkdownProblem[] = [];
  const push = (construct: string): void => {
    problems.push({ line: 0, construct });
  };

  if (/^\s{4,}\S/.test(line)) push("indented code block — code belongs in a fence");
  if (/^#{3,}(\s|$)/.test(line)) push("heading deeper than level 2");
  if (/^#+[^\s#]/.test(line)) push("heading without a space after the marker");
  if (/^>/.test(line)) push("blockquote");
  if (/^\s*[*+]\s/.test(line)) push("list marker other than '-'");
  if (/^\s*\d+[.)]\s/.test(line)) push("ordered list");
  if (/^\s*(?:-{3,}|\*{3,}|_{3,}|={3,})\s*$/.test(line)) push("horizontal rule or setext underline");
  if (/^\s*\|/.test(line)) push("table");

  const prose = proseOnly(line);
  for (const probe of INLINE_PROBES) {
    if (probe.pattern.test(prose)) push(probe.construct);
  }
  if (((line.match(/`/g) ?? []).length & 1) === 1) push("unclosed inline code");

  return problems;
}

export interface ParsedStatement {
  html: string;
  problems: MarkdownProblem[];
}

/**
 * Parse once. `problems` is what the gate refuses on; `html` is what the page renders. A statement
 * with problems still parses to something readable, because the gate is the refusal point and a
 * half-rendered page is better evidence than an empty one.
 */
export function parseStatement(source: string): ParsedStatement {
  const lines = source.replace(/\r\n/g, "\n").split("\n");
  const blocks: string[] = [];
  const problems: MarkdownProblem[] = [];
  let index = 0;

  while (index < lines.length) {
    const line = lines[index] ?? "";
    const lineNumber = index + 1;

    if (line.trimStart().startsWith(FENCE)) {
      const code: string[] = [];
      index += 1;
      let closed = false;
      while (index < lines.length) {
        const raw = lines[index] ?? "";
        if (raw.trimStart().startsWith(FENCE)) {
          closed = true;
          index += 1;
          break;
        }
        code.push(raw);
        index += 1;
      }
      if (!closed) problems.push({ line: lineNumber, construct: "unclosed code fence" });
      blocks.push(`<pre><code>${escapeHtml(code.join("\n"))}</code></pre>`);
      continue;
    }

    if (line.trim() === "") {
      index += 1;
      continue;
    }

    for (const problem of lineProblems(line)) {
      problems.push({ line: lineNumber, construct: problem.construct });
    }

    const heading = /^(#{1,2}) (.*)$/.exec(line);
    if (heading) {
      const level = (heading[1] ?? "#").length;
      blocks.push(`<h${level}>${inline(heading[2] ?? "")}</h${level}>`);
      index += 1;
      continue;
    }

    if (/^\s*- /.test(line)) {
      const items: string[] = [];
      while (index < lines.length) {
        const match = /^\s*- (.+)$/.exec(lines[index] ?? "");
        if (!match) break;
        items.push(inline(match[1] ?? ""));
        index += 1;
      }
      blocks.push(`<ul>${items.map((item) => `<li>${item}</li>`).join("")}</ul>`);
      continue;
    }

    const paragraph: string[] = [];
    while (index < lines.length) {
      const raw = lines[index] ?? "";
      if (raw.trim() === "") break;
      if (raw.trimStart().startsWith(FENCE)) break;
      if (/^#{1,6}(\s|$)/.test(raw)) break;
      if (/^\s*- /.test(raw)) break;
      paragraph.push(raw.trim());
      index += 1;
    }

    // A construct the subset does not model (already recorded as a problem) is rendered as plain text
    // rather than skipped: the gate's refusal is the only thing between it and a student, so the page
    // must show what is really in the file.
    if (paragraph.length === 0) {
      blocks.push(`<p>${inline(line.trim())}</p>`);
      index += 1;
      continue;
    }

    blocks.push(`<p>${inline(paragraph.join(" "))}</p>`);
  }

  return { html: blocks.join("\n"), problems };
}

export function statementProblems(source: string, where = "statement"): MarkdownProblem[] {
  const { problems } = parseStatement(source);
  return problems.map((problem) => ({ ...problem, construct: `${problem.construct} (${where})` }));
}

/** Render, or refuse: a statement outside the subset is a broken bank, not a page to improvise. */
export function renderStatement(source: string, where = "statement"): string {
  const parsed = parseStatement(source);
  if (parsed.problems.length > 0) throw new UnsupportedMarkdown(where, parsed.problems);
  return parsed.html;
}

const collapse = (text: string): string => text.replace(/\s+/g, " ").trim();

/**
 * The words a reader sees, with the subset's syntax removed. Paired with `htmlText` it gives the
 * property worth testing: rendering never drops or invents a word.
 */
export function statementText(source: string): string {
  const kept: string[] = [];
  for (const raw of source.replace(/\r\n/g, "\n").split("\n")) {
    const line = raw.trim();
    if (line === "" || line.startsWith(FENCE)) continue;
    kept.push(line.replace(/^#{1,6}\s+/, "").replace(/^-\s+/, "").replace(/`/g, ""));
  }
  return collapse(kept.join(" "));
}

export function htmlText(html: string): string {
  return collapse(
    html
      // Block boundaries separate words; inline tags do not, so `(` `code` `)` stays `(.)` instead of
      // turning into `( . )` and failing the comparison on spacing the reader never sees.
      .replace(/<\/(?:p|h1|h2|li|ul|pre)>/g, " ")
      .replace(/<[^>]+>/g, "")
      .replace(/&lt;/g, "<")
      .replace(/&gt;/g, ">")
      .replace(/&amp;/g, "&"),
  );
}
