# 0005 — Statement markdown, the web shell, and an honest submission screen

Status: accepted · 2026-10-27

Taken while building step 003.2b (task view + code-entry screen). Each row records the choice, the
reason, and what was rejected, because the next reader cannot reconstruct a decision from a diff.

## 1. Statements are a closed markdown subset with one renderer

Chosen: `web/src/lib/markdown.ts` parses and renders a five-construct subset — `#`/`##` headings,
paragraphs, fenced code blocks, `-` lists and inline code — and returns both the HTML and the list of
constructs outside the subset. `tools/validate-content.ts` imports that same parser and refuses a
statement that reports a problem.

Why: the two failure modes that matter are a construct rendered *differently* rather than refused, and
a construct silently dropped (a statement that loses its table still looks like a statement). One
parser means "supported" cannot mean two things in the gate and on the page, and because every
character is escaped before any tag is emitted, statements have no HTML surface to sanitise.

Rejected: a markdown library (a new dependency with a parser surface many times this size, accepting
constructs the corpus never uses — which converts "unsupported" into "rendered some other way");
hand-written HTML in statements (unconstrained, unescapable, and impossible to gate).

Consequence: a statement that needs a table, a link or an image must be rewritten as prose or a fenced
block, or the subset extended deliberately in this file's terms. The gate names the file and line.

## 2. Next.js 16.4.3 / React 19.2.3, `web/tokens.css` as the only styling source

Chosen: the app lives in `web/` with the panel's exact Next and React versions, the token file is
imported by the root layout, and layout CSS (`web/src/styles/app.css`) declares structure only —
no colour, no type size, no radius.

Why: decision 2 and ADR 0001 already chose TypeScript/Next for the UI. Matching the panel's React
line keeps one React in the hub, and keeping structure out of the token file is what let the twelve-row
gallery reuse one markup (design/README.md) — a theme that needs a markup edit is not a theme.

Rejected: Tailwind or a component library (a second styling pipeline beside the token layer the repo
already ships, and AGENTS.md invariant 4 names the token file as the single source); a separate app
per locale (two page copies that drift).

Consequence: `/[locale]/...` is the route shape and `app/[locale]/layout.tsx` is the root layout, which
is what puts the right language in `<html lang>` — the attribute that decides Thai line-breaking and
font fallback.

## 3. The submission screen refuses, and says why

Chosen: the code-entry screen accepts typed source and a `.cpp`/`.rs`/`.py` upload, validates
extension, language and a 64 KiB byte limit, and then refuses with one of two named reasons —
`judge-not-built` (003.4 waits on its host) or `unverified-task`. No source leaves the browser.

Why: nothing grades code yet, the `api` service does not exist, and repo AGENTS.md forbids inventing
an endpoint. A screen that reported "queued" against nothing, or rendered a verdict it did not have,
would be a fabricated result a student would trust. The refusal is a value returned by
`lib/submission.ts`, so a test asserts every refusal without a browser.

Rejected: a local submission store (a second persistence path beside the API that would ship as real
state), a disabled button with no explanation (the student cannot tell a closed door from a broken
one), and a mock judge (a verdict nobody verified, in the product whose whole point is verification).

Consequence: F-038 (the result screen) stays planned until the judge exists; the entry screen's
refusal is the record that the gap is known, not overlooked.

## 4. A draft task is rendered, labelled, and not submittable

Chosen: the task view renders any task in the bank and shows its real status — a draft carries a loud
*unverified — not student material* banner and its submit screen refuses.

Why: a task view that hides drafts cannot be used to review content before publication, and
publication is already gated by `validate-content` (three verification methods plus test data). The
banner keeps the state visible instead of substituting anything (invariant 6 forbids a fallback that
reads as real material).

Rejected: 404 for drafts (unreviewable content), rendering drafts unlabelled (a student cannot tell).

Consequence: the student-facing filter belongs to the stage/home listing (003.2c), not to this route.

## 5. The gate is five steps, and the sweep is falsified

Chosen: `tools/check-web.sh` runs typecheck → unit tests → bank sweep → production build → served-page
smoke; `tools/falsify-web-gate.sh` proves the sweep reddens on six broken banks; the content gate's
own falsification gained the statement-subset case (12 total).

Why: each step catches a class the others cannot see. `tsc` catches a missing dictionary key; the
sweep catches a page built from missing facts or a renderer that loses a word; the build catches a
server-only import reachable from a client component; the smoke catches a page that compiles and
serves the *wrong language* — proven by making the TH page serve EN copy and watching exactly those
two assertions fail (10 others stayed green).
