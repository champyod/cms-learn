# Handoff — the frontend design decisions

This file records what the frontend's visual decisions are, what is still open, and how a build
applies them. It replaced the session brief of the old decision track: the review tool that used to
live in `design/review/` was removed, because the Vite preview at `design/` renders the real pages
and a tool that re-drew them by hand in HTML strings was a second, drifting copy of the product.

## What the record is

`design/answers.json` holds the decisions taken so far — a JSON map from a decision area to the
chosen option. `design/conflicts.json` holds the three places where a decision deliberately reopened
an earlier one: full-width prose lines (chosen over the capped reading window), the task bank as a
table (chosen over the one-rule-per-section colour hierarchy), and the terminal error page (chosen
over the plain full error page drawn first).

## Decisions taken (55)

| Decision | Chosen |
|---|---|
| energy | balanced |
| technicality (register) | tool |
| era | terminal / early computing |
| voice | neutral product voice |
| logo | mark + wordmark, no header navigation |
| ground | warm black `#141210`, ink `#ece5da`, muted `#ada395`, line `#322c25` |
| accent | emerald `#10b981` |
| accent-count | one accent + semantic status set |
| scheme | ink & emerald (dark `#12140f`/`#10b981`, light accent `#0a7d57`) |
| light-set | deepened recorded hues: accent `#086043`, status `#3e5d00` / `#635400` / `#ad0000` / `#0054a2`, all ≥ 7.03:1 on `#f7f8f3` |
| status | conventional hue + glyph (✓ / ! / ✕ / i) |
| contrast | WCAG AAA (7:1 body / 4.5:1 large) |
| theme | both themes, follow the OS; a user override is a later addition |
| colour-hierarchy | type plus one rule per section; the accent never carries rank |
| pairing | three families: display, text, code |
| latin-face | Inter |
| thai-face | Prompt |
| display-face | Trirong, titles only |
| scale | 1.333 (perfect fourth) |
| base-size | 16 px |
| measure | full width, with the reading-window cost accepted (see conflicts.json) |
| hierarchy | size + weight + ink + space |
| numerals | mono digits, slashed zero (Commit Mono for verdict numbers) |
| code-face | distinct mono on a tint |
| shell | split pane on the task page only; bar + column elsewhere |
| width | 1024 px cap |
| grid | single column, ASSUMED — the operator said a heavier grid was "splitting for nothing"; reopen if wrong |
| density | dense lists, airy statements |
| nav-ia | three plain links: Curriculum, Tasks, Progress |
| header-info | three links plus search on the right, then the language control and the account |
| home | the map: a relative graph of topics for choosing |
| task-list | table with a header band and striped rows (see conflicts.json) |
| spacing | 4 px base |
| muted-tone | darken to `#ada395` (7.52:1 on the ground) |
| radius | 2 px |
| elevation | 2 px border |
| texture | fine noise (4% grain, one SVG tile) |
| button-prominence | solid fill |
| button-form | rectangular body |
| input | `›` chevron, name as placeholder, no label line |
| topic-chooser | one search field with tokens above a filtered list |
| table | hairlines with a sticky header |
| difficulty | number in the data, filled squares in the table |
| empty | nearest alternative with tasks and a filter to switch to it |
| loading | skeleton blocks in the final row shape |
| error | a dedicated full error page |
| error-page-layout | a terminal with clickable command rows (see conflicts.json) |
| statement-layout | resizable, collapsible split, stacked on a narrow screen |
| statement-mode | mixed, one voice per section: article, specification, transcript |
| editor | follows the page's ground, ink and accent |
| submit-placement | floating action with Ctrl+Enter |
| verdict | a numbered list of tests that opens in place, failed row first |
| sample-note | a note that traces the example's own numbers, naming no technique |
| sample-io | tabbed examples, input beside output, note beneath |
| limits | a small table in the statement pane: time, memory, each labelled |

## How a decision reaches the product

`web/app.css` maps the daisyUI theme entirely through token variables —
`--color-base-100: var(--bg)`, `--color-primary: var(--accent)`, `--radius-field: var(--radius)`,
`--border: var(--border-w)` — and `web/tokens.css` is the single token source. The Vite preview
applies the record on top of `web/tokens.css`: `design/answers.json` is imported in
`design/main.tsx`, and the variables the answers set (`--bg`, `--text`, `--muted`, `--border`,
`--accent`, `--accent-ink`, `--radius`, `--border-w`, the type sizes, the spacing scale) are written
onto the document element so every real page renders in the recorded direction. A `?theme=off`
query parameter turns that off to compare against the shipped tokens.

What the record does not yet fill keeps its shipped value: the five surface names
(`--surface`, `--surface-2`, `--surface-3`, `--border-strong`, `--faint`), the four status hues
(`--ok`, `--warn`, `--bad`, `--info`), and `--font-mono` (Arundina Sans Mono stands in until the
code family is decided). Editing `web/tokens.css` by hand remains the way to change those.

The templates are output: `design/pages/*.tsx` is the source and `api/templates/*.html` is
regenerated by `bun run tools/port-templates.ts`, per ADR 0067.

## Decisions still open (24)

Colour: status-hues (the four hues on the dark ground) and surface-ramp (the five surface tones and
whether faint carries text) — plus the light face's muted tone, which no dimension covers. Type:
code-family (which monospace sets the editor). Components: selection is the one control still open.
Task page: all seven decided, from the statement split to the limits table. Motion: motion-level,
motion-timing, progress-anim, sound (0 of 4). Access: lang-switch, lang-display, focus, text-size,
theme-toggle, reduced-motion (0 of 6). Information: task-card, statement-sections, verdict-fields,
progress-metrics, gamification, stage-card (1 of 7 decided: header-info). Output: print (0 of 1).
Behaviour: breakpoint, credits (0 of 2). Direction: metaphor (energy, technicality, era, voice and
logo are decided).

The protocol is unchanged: one decision per turn, asked of the operator, every option stated with
the reason it wins or loses, nothing decided by derivation or by an agent. Decisions land in
`design/answers.json` as they are taken; this table and the taken list above move with it.

