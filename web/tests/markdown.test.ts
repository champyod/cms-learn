import { describe, expect, test } from "bun:test";
import {
  UnsupportedMarkdown,
  htmlText,
  parseStatement,
  renderStatement,
  statementText,
} from "../src/lib/markdown";

const SUPPORTED = `# Range Sum

Answer \`q\` queries over an array.

## Input

\`\`\`
5 2
3 1 4 1 5
\`\`\`

- \`1 <= q <= 200000\`
- indices are 1-based
`;

describe("statement markdown", () => {
  test("renders the subset as semantic html", () => {
    const html = renderStatement(SUPPORTED);
    expect(html).toContain("<h1>Range Sum</h1>");
    expect(html).toContain("<h2>Input</h2>");
    expect(html).toContain("<code>q</code>");
    expect(html).toContain("<pre><code>5 2\n3 1 4 1 5</code></pre>");
    expect(html).toContain("<ul><li><code>1 &lt;= q &lt;= 200000</code></li>");
  });

  test("invents no markup that was not asked for", () => {
    expect(renderStatement("plain paragraph")).toBe("<p>plain paragraph</p>");
  });

  test("escapes text so a statement can contain angle brackets and ampersands", () => {
    const html = renderStatement("constraints:\n\n```\na < b && b > c\n```\n");
    expect(html).toContain("a &lt; b &amp;&amp; b &gt; c");
    expect(html).not.toContain("< b");
  });

  test("preserves every word of the real statements", () => {
    for (const source of [SUPPORTED]) {
      expect(htmlText(renderStatement(source))).toBe(statementText(source));
    }
  });

  test("refuses each construct outside the subset, naming the line", () => {
    const cases: ReadonlyArray<{ source: string; construct: string }> = [
      { source: "# ok\n\n[link](https://example.com)\n", construct: "link" },
      { source: "### too deep\n", construct: "heading deeper than level 2" },
      { source: "> quoted\n", construct: "blockquote" },
      { source: "| a | b |\n", construct: "table" },
      { source: "1. first\n", construct: "ordered list" },
      { source: "* starred\n", construct: "list marker other than" },
      { source: "**bold**\n", construct: "bold" },
      { source: "    indented code\n", construct: "indented code block" },
      { source: "a <span>b</span>\n", construct: "raw HTML" },
      { source: "trailing `code\n", construct: "unclosed inline code" },
      { source: "```\nunclosed fence\n", construct: "unclosed code fence" },
    ];

    for (const { source, construct } of cases) {
      const { problems } = parseStatement(source);
      const named = problems.map((problem) => problem.construct).join(" | ");
      expect(named).toContain(construct);
      expect(problems[0]?.line).toBeGreaterThan(0);
    }
  });

  test("code spans protect the characters inside them", () => {
    // `a|b` and `a_b` are code, not a table or emphasis: the check must read prose only.
    const { problems } = parseStatement("compare `a|b` with `x_y`\n");
    expect(problems).toEqual([]);
  });

  test("renderStatement throws instead of dropping a construct", () => {
    expect(() => renderStatement("[link](x)\n", "statement.en.md")).toThrow(UnsupportedMarkdown);
    try {
      renderStatement("trailing `code\n", "statement.en.md");
    } catch (error) {
      expect((error as UnsupportedMarkdown).problems.length).toBe(1);
      expect((error as Error).message).toContain("statement.en.md");
    }
  });
});
