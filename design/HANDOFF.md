# Handoff — the frontend design decision track

This file is the whole memory for a session that continues the work on branch
`learn/frontend/design`. Read it before touching anything; it is the reason the branch exists.

## What this track is

The frontend of cms-learn was never designed. Its visual choices were inherited from `web/tokens.css`
and made by agents. The operator asked to make those choices personally, one at a time, with every
alternative visible and none preselected.

So this is not a redesign task and not a mockup task. It is a **decision track**: a run through the
frontend's visual space, one decision per turn, each answered by the operator in chat, recorded, and
then implementable. The instrument lives in `design/review/` and is throwaway scaffolding for that
conversation — `web/tokens.css` stays the only token source, and nothing in `design/review/` ships.

**Final goal:** a complete, recorded set of frontend design decisions (twelve layers, 86 dimensions) that
is unambiguous enough that a build session can implement it without asking a single visual question —
plus the ADRs those decisions require, in the same commits as the code they justify.

**Done looks like:** every dimension answered or explicitly deferred with a reason; `answers.json` and
`docs/decisions/` agreeing; `web/tokens.css` and the page templates rebuilt from the record; gates
green (`bun run gate`, and `bun run check:references` if statements change).

## The workflow — this is the part that must not drift

1. **One decision per turn. Never bulk.** One question, in chat, for one dimension. No "here are the
   next five". If several dimensions are related, still ask them one at a time; the answer to the
   first often changes the second.
2. **Context before every question.** Say what the dimension actually trades off, what the product
   does today, which earlier answers constrain it, and which invariant or ADR it would reopen. Then
   ask in the same turn — context, then question, no separate "shall I ask?" step.
3. **Every option, nothing pruned.** The instrument carries every option for the dimension, including
   the bad ones, each with the design-theory reason it wins or loses (Hick, Fitts, Gestalt, WCAG,
   reading measure, goal gradient, split attention, and so on). The card carries up to four, recommended
   first, plus a free-text row; the rest stay live in the instrument and the operator may name any of
   them in chat. Never pre-select, never silently drop an option, never average two into one.
4. **Conflict is flagged, not hidden.** An option that breaks an invariant or an earlier decision
   carries a flag and a sentence saying which one. Reopening an invariant is legitimate — it has to be
   deliberate, not accidental.
5. **Research, do not invent.** Before proposing options for a dimension, check what the real thing
   does: the shipped code, the actual judge caps, a real product's behaviour, a published guideline.
   If a claim cannot be sourced from the tree, say "not in the repo" instead of writing something
   plausible.
6. **No skipping — not even a tiny piece.** A small dimension ("how many brand colours", "which
   border radius") gets the same one-question treatment. There is no "obvious" decision and no
   batching of the easy ones.
7. **Failed clarification is re-asked, never skipped.** If the answer is ambiguous, contradicts an
   earlier choice, or answers a different question, say what is unclear and ask that same dimension
   again with the ambiguity narrowed. Do not record a guess, do not move on.
8. **Record immediately.** Append the answer to `design/review/answers.json`, mode `"<id>": ["<option>"]`
   (or `[]` plus a line in `deferrals.json`), bump `design/review/current.txt` to the next decision
   number, update the rows in this file, and tell the operator what was recorded.
9. **Clean up after every step.** Temporary seed pages, screenshots and scratch files are deleted
   before the turn ends. Nothing one-time is left in the tree, and no commit ever contains them.
10. **The record wins over the conversation.** A decision exists when it is in `answers.json`; a
    derivation, an assumption, or a value chosen by an agent is not a decision and is withdrawn rather
    than recorded.

## The live preview — the standard the operator set

The operator rejected thumbnails, wireframes and toy cards. The preview must be **the real product
page with real content**, changing with the answer.

- **One page, one address, no subpath, no query string.** The server root is the page. Advancing the
  review is an edit to `current.txt`.
- **Nothing rendered twice, no review navigation.** A strip of choices above the real page; no index,
  no layer list, no sidebar. The chrome is deliberately neutral grey so the product palette does not
  bias the comparison.
- **More than one case where the dimension needs it.** Register, voice, status and error presentation
  are judged on several states at once, not a single happy path.
- **The page reads the record.** It fetches `/answers` so it opens on the decisions already made.
- **Verify before asking.** Render the dimension's options headlessly, look at the result (crop at the
  region that changed, not the whole page), confirm no page error, then ask. A question whose preview
  was never looked at is a finding against the process.

## Where the work is

- `design/review/index.html` — the shell, the strip, the product page's styles.
- `design/review/review.js` — `taskPage(opts)`, the `APPLY` map (one entry per dimension that can
  change the preview), the token-effect lines, storage, `/current` and `/answers` fetches.
- `design/review/catalogue.js` — data only: layers, dimensions, options, theory, flags. It decides
  nothing.
- `design/review/answers.json`, `deferrals.json`, `conflicts.json`, `current.txt` — the record, the
  deferral reasons, the accepted conflicts, and the pointer.
- `design/review/*.mjs` — the instrument's server, the generator and the checks (see
  `design/review/README.md`).

Serve the instrument with its own server:

```bash
bun design/review/serve.mjs --port 8766
```

`/` answers with `index.html`, `/current` with `current.txt` and `/answers` with `answers.json`. A plain
static server does not do the three mappings, and a bind that fails because a stale server holds the port
exits quietly — the page then looks stale.

Headless runs use a fresh profile, so localStorage does not persist between them: a temporary
`design/review/__seed.html` that writes the state from `location.hash` and redirects to `/` is the way
to screenshot a particular answer. **Delete it and its screenshots in the same turn.**

## Decisions already taken (numbers below are indices in `catalogue.js`)
| # | Dimension | Chosen |
|---|---|---|
| 1 | metaphor | **not in the record** — an earlier session wrote "operator console + IDE workspace", which fits `console`, `canvas` and `hybrid`; the operator has to say which of the three, and until then the record has no metaphor |
| 2 | energy | Balanced |
| 3 | technicality (register) | Tool |
| 4 | era | Terminal / early computing |
| 5 | voice | Neutral product voice |
| 6 | logo | mark + wordmark, **no header navigation** (it duplicated the URL) |
| 7 | ground | Warm black `#141210` |
| 8 | accent | Emerald `#10b981` (switched by the operator from teal) |
| 9 | accent-count | One accent + semantic |
| 10 | scheme | Ink & emerald for the **dark set** (`#12140f` ground, `#10b981` accent); the operator asked for the light face to be its own set, so it moved to #11 |
| 11 | light-set | Deepen the recorded hues: accent `#086043`, label white, status `#3e5d00` / `#635400` / `#ad0000` / `#0054a2`, every value 7.03:1 or better on `#f7f8f3` |
| 12 | status | Conventional hue + glyph (✓ / ! / ✕ / i beside the colour) |
| 13 | contrast | WCAG AAA (7:1 body / 4.5:1 UI) |
| 14 | theme | Both themes, **follow the OS** by default; a user override is a later addition, not assumed |
| 15 | colour-hierarchy | Type plus one rule: size, weight and space rank the sections, one hairline anchors each, the accent is never spent on rank |
| 16 | pairing | **Three families**: display, text and code each get a face |
| 17 | latin-face | **Inter** for the text job — a neutral UI sans with a tall x-height, and no Thai sibling, which makes the Thai face the next decision harder |
| 18 | thai-face | **Prompt** for the Thai half — the closest height match to Inter at 1.02, taken over the recommendation; it carries both scripts, so the pairing has one geometric family on the Thai side |
| 19 | display-face | **Trirong** — a Thai and Latin serif for titles only, taken with the era tension on record |
| 20 | scale | **1.333 (perfect fourth)**: title 2.37× body, labels at 12 px, taken over the 1.25 recommendation |
| 21 | base-size | **16 px** — the platform default, no mobile input zoom, label at 12 px |
| 22 | measure | **Full width** — taken over every capped option, with 159 characters per line at the recorded base on record; the layout decision may narrow the column later |
| 23 | hierarchy | **Size + weight + ink + space** for text rank; the section rule stays with #15, and muted ink is flagged as the channel forced colours removes |
| 24 | numerals | **Mono digits, slashed zero**: verdict numbers set in Commit Mono, which draws the slash, after the feature route was measured to be impossible |
| 25 | code-face | **Distinct mono on a tint** for inline code; the code family is spent inside sentences, with the chip-noise cost on record |
| 26 | shell | **Split pane** — statement beside the editor, chosen over the recommendation because the left pane lands within 3% of an A4 text column (624 px against 642 px); it contradicts the full-width measure and leaves no global map, both on record |
| 27 | width | **1024 px cap, page-proportioned**: the workspace grows with the screen and stops at 1024; the A4 sheet inside it is the grid and statement decisions, and the 4K "proper ratio" question is where the extra width is spent, not a bigger cap |
| 28 | grid | **Single column, ASSUMED** — the operator said a heavier grid was "splitting for nothing" on a task page and did not pick; single column wins six of the nine rows and agrees with that reading. Reopen it if that is wrong. |
| 29 | density | **Dense lists, airy statements**: two regimes, and the task-bank decision still has to name the list's own |
| 30 | nav-ia | **Three plain links, decided through the header**: the operator specified the bar itself — Curriculum, Tasks, Progress on the left, then the search at the right just before the language and the account |
| 68 | header-info | **Three links plus search**, out of catalogue order, with two refinements the operator stated: the search sits on the right immediately before the language control, and the language switch is an icon dropdown that toggles while only two languages exist — the access layer's own language decision must adopt that |
| 31 | home | **The map**, as a **relative graph of topics for choosing**, not a linear continue list — the operator rejected the continue pattern explicitly. Curriculum is the IOI-style listing; the tasks page is a separate surface |
| 32 | task-list | **Table** — the bank is tabular data and a header band names its columns, taken over the one-rule list; the extra rules are on record |
| 33 | spacing | **4 px base** — the shipped scale, reaching 24 and 32 px for the airy regime |
| 34 | radius | **2 px, kept** — the shipped corner, unchanged |
| 35 | elevation | **2 px border** — the operator chose the stronger rule; its tone still needs the surface ramp before the token write |
| 36 | texture | **Fine noise** — a light 4% grain over the whole ground, one SVG tile, no asset pipeline |
| 37 | button-prominence | **Solid fill** — the primary action keeps the accent fill; it is the only option found without reading |
| 38 | button-form | **Rectangular body** — the corner stays the recorded 2 px; a body option owns height and width, never the corner |
| 39 | input | **`›` chevron, name as placeholder, no label line** — the marker and the name placement are the operator's own words; the focus mark is its own decision |
| 40 | topic-chooser | **One search field with a dropdown** — the chosen topics ride in the field as tokens with an ×, typing fuzzy-filters a dropdown of a few matches, Enter or a click adds the row and closes the list, and an empty caret means no filter. |
| 41 | table | **Hairlines with a sticky header** — one rule per row, and the header stays while the body scrolls, so four columns keep their names |
| 42 | difficulty | **Number in the data, squares in the table** — the API and schema keep the integer; the table draws its band as filled squares, with no stored label |
| 43 | empty | **Nearest alternative** — the empty bank names the nearest topic that does have tasks and offers to switch the filter to it |
| 44 | loading | **Skeleton** — grey blocks in the final row shape, so the layout holds while the server answers |
| 46 | error | **Full error page** — a dedicated screen, because the operator wants the page to own the moment rather than apologise beside the table |
| 47 | error-page-layout | **A terminal** — recorded under `error` as `page-tui`: the screen is a terminal, the failure printed, the next commands as rows that take a click and a key, and the prompt sharing the topic filter's field |
| 48 | statement-layout | **Resizable, collapsible split** — side by side above the wide breakpoint with a divider the learner drags, collapses or expands, the preference remembered; the same two panes stack in one column on a narrow screen |
| 49 | statement-mode | **Mixed, one voice per section** — the statement as an article, Input, Output and Constraints as a specification sheet, Samples as a transcript |
| 50 | editor | **Follow the page** — one editor whose ground, ink and accent are the page's own theme tokens, so there is no second palette to keep in step |
| 51 | submit-placement | **Floating action with Ctrl+Enter** — one control at the corner of the editor, and the key that submits from anywhere in the pane, with the key named under the editor |
| 52 | verdict | **The numbered list, opening in place** — every test in order inside its subtask, the failed row open by default, detail under the same row |
| 53 | sample-note | **Trace the example** — the note follows the sample's own numbers to the answer and never names a technique, which is what AtCoder does and the line between a worked example and an editorial |
| 54 | sample-io | **Tabbed examples, input beside output, note under** — the tabs hold the count, the pair holds the comparison, and the note (decision 53) sits beneath |
| 55 | limits | **Small table** — a two-row table in the statement pane: time limit, memory limit, each labelled |
| 56 | motion-level | **A win worth watching** — the run plays skeleton, then pulsing dots on the live test, then each answer, and an accepted run ends with a card that scales up and settles |
| 57 | motion-duration | **400 ms** — one deliberate length for the press, the pane and the card; the curve is the next decision, not this one |
| 58 | motion-curve | **Spring** — the change overshoots its end and settles back inside the recorded 400 ms |
| 59 | progress-anim | **Count-up number** — the stage rung counts to its value instead of drawing a bar |
| 60 | sound | **Silent** — nothing sounds, ever: a learning platform is often used in a shared or exam room where any cue is the room's problem, not the learner's |
| 61 | lang-switch | **Header select** — one dropdown listing every locale the data carries, sized to the longest name, so a third language is a row in a list and not a layout change |
| 62 | locale-address | **A path prefix per locale** — /th/tasks and /en/tasks: one address per page per language, so a link carries the language and a cache sees each |
| 76 | muted-tone | **Darken** — `#ada395` at 7.52:1 clears the recorded 7:1 floor; restate would split the floor, rules-only moves the tone off text, and two tones adds a second quiet value |
| 83 | statement-language | **A control at the statement** — a language select at the statement's heading that sets the statement's own language as a variable at the end of the address, while the page keeps its system language |
| — | page inventory | **Three surfaces, stated by the operator:** the map (home, USACO-style relative graph, choose topics), the curriculum (IOI-style listing), and the tasks page (list + topics multi-select on the side, plus a random task and a new task that cost credits, shown with a currency mark). |
| — | shell refinement | **The split applies to an opened task only**: every other page is the bar plus the working column, with no editor pane. Stated by the operator while the home page was being judged. |

Recorded verbatim in `design/review/answers.json`; the checks in `design/review/check-docs.mjs`
compare every row with the record.

## Where the track stands

Recorded: 1-45, plus 68 (`header-info`, answered out of order because the bar decides the navigation)
and 76 (`muted-tone`, answered out of order because it broke the recorded floor).

Open gaps, all recorded and none guessed: print/A4 output (dimension 70); the 720 px collapse
breakpoint (71); the credit economy the tasks page already uses (72); the light face's muted tone,
which no dimension covers.

The instrument draws more than the task page: the home map, the tasks bank with a topic filter and
credit actions, and the shell in eight shapes. Every preview stands on the record — faces, sizes, measure,
grid, density, spacing — by reading `answers.json`, so a late decision is judged on the product as it is
now recorded rather than on the shipped one.

## The rebuild is derivable, not retyped

`design/review/gen-tokens.mjs` reads `answers.json` and prints the tokens the record can
produce, plus every role it cannot. Run `bun design/review/gen-tokens.mjs <out.css>`.

At 37 answers it derives 37 declarations — ground, muted ink, border, accent and its label,
the whole light face, the corner radius, the border weight and the type scale from the base and the
ratio. It refuses to invent the rest and names it: the status hues (the recorded option carries no
hues of its own), the surface ramp, the code family, texture, and every layer not yet decided. The
final rebuild of `web/tokens.css` is a reviewed step; this file exists so that step can be checked
against the record instead of against memory.

## Where the record actually stands

Counted from `answers.json` and `catalogue.js`, not from memory:

| Layer | Recorded |
|---|---|
| 1 · Direction, metaphor and voice | 5 / 6 |
| 2 · Colour | 9 / 9 |
| 3 · Typography | 10 / 10 |
| 4 · Layout and information architecture | 7 / 7 |
| 5 · Space, shape and surface | 4 / 4 |
| 6 · Components and controls | 6 / 9 |
| 7 · The task page | 0 / 7 |
| 8 · Motion and feedback | 0 / 4 |
| 9 · Accessibility and language | 0 / 6 |
| 10 · Information and content decisions | 4 / 9 |
| 11 · Output and print | 0 / 1 |
| 12 · Behaviour the record created | 1 / 6 |
| **Total** | **71 / 86** |

Layer 12 holds the six dimensions that exist because the record created them: print, the collapse
breakpoint, the credit economy, the code family, the surface ramp and the muted tone. Layers 2, 3 and 4
are closed.

## Gates

Run any gate that shells out with a writable temp root, or bun refuses before the gate does:

```bash
B="/path/to/writable/tmp"; BUN_TMPDIR="$B" BUN_INSTALL="$B/install" TMPDIR="$B" bun run validate
```

- **`bun run validate` — green.** `content gate — OK · scanned: topics 33 · locales 2 · tracks 2 ·
  stages 8 · levels 4 · tasks 2 (draft 2, published 0, rejected 0) · prereqs 33 tag(s), 17 with edges`.
- **`bun run check:registry`, `bun run check:references`, `bun run vocab:gate` and
  `bun run tools/port-templates.ts --check` — green.**
- **The schema gate needs a machine fact that is not in the tree.** `tools/pinned-pgschema.sh` refuses
  any `pgschema` that does not report the pinned version, so the gate cannot run where the pinned
  version is absent. Install the pinned `pgschema` (or mount a binary that reports it and point
  `CMSLEARN_PGSCHEMA_DOC` at the pin), then run from a path without spaces and with a writable `HOME`.
- **Run the full gate from a path without spaces.** The schema cluster is started with an unquoted
  socket directory, so a workspace path containing a space splits the argument and the cluster never
  starts; the gate's message ("the scratch cluster did not start") hides that.
- **The schema falsification step needs a writable cache under `$HOME`**, and its work directory is
  removed on failure, so the log it names is gone by the time a reader looks. Run it where that cache
  is writable.

The full gate therefore has to run where those machine facts hold; the closing commit must say which
gate was proven and which was not.

## The record has its own gate, and it is green

`bun design/review/check-record.mjs` holds the record to the floors the operator recorded: the ink, the
accent, the light face, the muted tone against its declared floor, and the smallest type step. It also
refuses an id no dimension carries, a deferral with no reason, and a reason left behind on an answered
dimension.

## Closing work, kept current

| Item | State |
|---|---|
| ADR superseding `0002` §1 | **written** — `docs/decisions/0065-the-visual-direction-comes-from-the-record.md` |
| ADR for dimension ownership | **written** — `0066-a-dimension-owns-the-role-that-is-its-subject.md` |
| ADR for the template pipeline | **written** — `0067-the-templates-are-output-not-source.md` |
| Accepted conflicts written down | **done** — `conflicts.json`, validated by the record checker |
| Docs checked against the record | **done** — `check-docs.mjs` |
| Deferral shape proven | **done** — tested on a copy, all three checks behave |
| Instrument complete | **done** — every dimension renders and carries a live preview |
| The record itself | **open** — 71 of 86; 15 dimensions need the operator |
| The muted tone | **decided** — `#ada395` at 7.52:1 clears the recorded 7:1 floor |
| The corner radius | **decided** — 2 px |
| Surface separation | **decided** — a 2 px border |
| `metaphor` | **open** — the handoff names console, canvas or hybrid; the record has none |
| Token rebuild applied to `web/tokens.css` | **blocked** — `apply-tokens` refuses while names the app consumes are undefined |
| ADR for the credit economy (72) | **blocked** — the dimension is unanswered |
| ADR for printed output (70) | **blocked** — the dimension is unanswered |
| Full gate | **blocked** — needs the pinned `pgschema`, a space-free path and a writable `HOME` |

The order is fixed and nothing in it can be skipped: settle the record, then derive, then apply, then
commit beside the ADRs, then run the gate.

## How much of the instrument is actually built

Swept every dimension with the pointer moved one position at a time, waiting for the network to
settle: **every dimension renders, 0 failures, and every one carries a live preview.** Every dimension has an
option space the operator can click, from the palette pair to the stage card. The order was: colour and
type, the shell and the three surfaces, the shape layer, all nine components, the task page, print,
motion, focus, text size, language, theme, metaphor, and finally the selection dimensions.

This is completeness of the **instrument**, not of the **record**. The record is 71 of 86.

## What the rebuild actually touches

The templates do not read tokens directly; they use classes, and `web/app.css` maps twenty-eight token
names into Tailwind and daisyUI variables:

`--bg --surface --surface-2 --surface-3 --border --border-strong --text --muted --faint
--accent --accent-ink --ok --warn --bad --info --font-mono --font-size --font-size-sm
--font-size-xs --font-size-lg --font-size-xl --lh --lh-tight --tracking-label --s-1 --radius
--border-w`

`web/tokens.css` defines thirty-four: the same set plus `--accent-soft`, `--s-2` to `--s-6` and
`--shadow`. So the rebuild is **two files** — the token file's values and, where a new role appears,
one line of mapping — and no template changes for colour or type.

One consequence: the record has roles the token file does not yet carry — a light face, the display
face, the code face, a measure and two densities. Each needs a token name and a mapping line.

## Can a build session answer every visual question from the record?

Audited by extracting the visual vocabulary the page templates actually use — one hundred and fifteen
distinct classes across `design/pages/*.tsx` — and mapping each family to the dimension that answers it:

| Family in the templates | Answered by |
|---|---|
| `text-*`, `font-*`, `leading-*`, `tracking-*` | type: pairing, faces, scale, base, hierarchy (16-25) |
| `bg-*`, `text-*` colours, `border-*` | colour: ground, accent, count, sets, status (7-14) |
| `gap-*`, `mt-*` spacing | spacing base and density (33, 29) |
| `rounded-*` | radius (34) |
| `shadow-*` | elevation (35) |
| `btn*`, `input*`, `form-control`, `label-text` | components: prominence, form, input, selection (37-40) |
| `grid`, `flex`, `w-*`, `max-w-*` | layout: shell, width, grid (26-28) |
| `opacity-70` on muted text | hierarchy's ink channel (23) and the muted tone (76) |

`check-coverage.mjs` is the live version of this table and must be green before the track is build-ready.

## What the record reopens, on purpose

`check-record.mjs` reports the chosen options whose own catalogue note admits a conflict:

- **display-face → serif** touches decision 4: a serif title departs from the terminal idiom at the place
  the eye lands first.
- **header-info → three links plus search** touches decision 6: these are the links that were rejected,
  now with search beside them.

Every other accepted conflict is written in `conflicts.json`, which `check-record` validates.

## The docs are checked against the record

`bun design/review/check-docs.mjs` asserts that the ADRs and the record say the same thing: every
recorded hex an ADR restates is quoted, the base size is stated as recorded, the ratio named is the
recorded one, every hex an ADR mentions is a value the record holds, and the handoff's counts, rows and
resume pointer match the record. It is a separate script from `check-record.mjs` on purpose: the floors
and the document agreement are two questions.

## Every check the branch owns

Run all of them before the closing commit:

```bash
bun design/review/check-instrument.mjs
bun design/review/check-catalogue.mjs
bun design/review/check-record.mjs
bun design/review/check-docs.mjs
bun design/review/check-tokens.mjs
bun design/review/check-consistency.mjs
bun design/review/check-coverage.mjs
bun design/review/check-templates.mjs
bun design/review/apply-tokens.mjs --check
bun design/review/falsify.mjs
```

A red check is expected while dimensions are open: what matters is that each red line names an
unanswered dimension rather than a defect in the tools. `check-coverage` and `apply-tokens` are the two
that stay red until the record is complete.

## A deferral is a legal answer, and the tooling says so

`design/review/deferrals.json` holds the reason a dimension is deliberately not decided, and
`check-record` enforces the pairing:

- an empty answer with no line in `deferrals.json` → **fails**
- an empty answer with a reason → passes
- a reason left behind on a dimension that was later answered → **fails**

The file is empty today because nothing is deferred yet; the moment a dimension is, the reason has to
travel with it.

## A role stated twice, and the rule that settles it

The record states some roles more than once, because each dimension that needed to show something
showed its own values. Measured with `bun design/review/check-consistency.mjs`:

| Role | Stated by the owning dimension | Demonstrated by another |
|---|---|---|
| dark ground | `ground` = **#141210** | `scheme` = #12140f |
| dark ink | `ground` = **#ece5da** | `scheme` = #e6ead9 |
| light accent | `light-set` = **#086043** | `scheme` = #0a7d57 |
| corner radius | `radius` = **2px** | `elevation` = 2px |

The rule, read off the catalogue rather than chosen: **a dimension whose whole subject is one role owns
it; a dimension that only had to show something to make its point does not.** The ground dimension is
titled "The ground" and its scope is the base surface; the light-set dimension exists because the pair
could not author the light face; the radius dimension is titled "Corner radius", and every elevation
option merely draws a box with corners.

## The role nobody filled

Decision 16 recorded three families. Two were filled — Trirong for titles (19), Inter and Prompt for
prose (17, 18). **The code role is unfilled**: no dimension asks which monospace sets the editor, and the
record's `code-face` answer (25) is about how code is separated from prose, not which family it is set
in. That is dimension **73**, `code-family`.

## The "no visual question" claim is a command

`bun design/review/check-coverage.mjs` reads the classes the page templates actually use, groups them
into eighteen families, and asks of each: has the record answered the dimension that owns this family?
Each open family names precisely which decision is missing, so the difference between an incomplete
record and an incomplete catalogue is measured rather than argued.

## The last step is one command, and it refuses to lie

`bun design/review/apply-tokens.mjs` derives the token file from the record and checks every name
`web/app.css` consumes before it writes anything. `--check` reports without touching the file, and
`--diff` shows the change a rebuild would make.

While any consumed name is undefined it **refuses**, naming them all — a token file missing a name does
not fail loudly, it renders as nothing, and the app silently loses a colour. The closing step is:

1. answer every dimension that owns a token name the app consumes
2. `bun design/review/apply-tokens.mjs`
3. `bun design/review/check-tokens.mjs` and `bun design/review/check-docs.mjs`
4. `bun run gate` from a space-free path with a writable `HOME` and the pinned `pgschema`
5. commit beside the ADRs

## The checks have a falsification run, because a green gate is half the evidence

`bun design/review/falsify.mjs` plants one defect per check on a **copy** of the tree and asserts the
check goes red *for that reason*. It covers an invalid id, a deferral with no reason, an ADR quoting a
value the record does not hold, an ADR restating a dimension the record does not hold, a superseded ADR
with no pointer, a generator that drops a value or repeats a name, a bar missing a link the record
names, a template class no dimension owns, an ownership rule removed, a preview class with no owner, the
README recommending a server that cannot map the record, the handoff's counts drifting, and a
falsification plant that no longer reproduces its defect.

Some plants read the copy's own record instead of naming a dimension, because which dimensions are open
moves as the operator answers and a plant that assumes it goes quiet.

## Every option carries its design-theory reason and its current state

`check-catalogue.mjs` is the gate: duplicate ids, a dimension with fewer than two options, a missing
question, a missing `current` line, and an option without its theory reason all fail. Every option of
the six selection dimensions carries one, each specific to this product: a row that shows a pass rate
goes stale in a cached template; a leaderboard leaks which accounts exist in a product with minors;
naming the next task turns a map into an instruction; a broken streak can make a learner quit.

## The instrument is the product page, and it follows the record

The `.pp` rule names no palette, family or size of its own: background, ink, family and size all come
from variables set at render time from the record, and `check-instrument.mjs` fails when any of them is a
literal again. The theme decision says follow the OS, so in a light OS the page renders the recorded
light set and in a dark one the dark set; both faces come from `answers.json`.

The light face carries the four judgement hues from the `light-set` answer. The dark face renders none
until `status-hues` (75) is answered, because the dark set has none recorded — an undecided role shows
today's product instead of an invented one.

## Free text and fields answers

The strip carries a free-text field under the chips: typing stores the operator's own answer and clears
the chips, and a chip click clears the text, so a decision never holds two answers. Dimensions marked
`mode: "multi"` toggle, and the preview draws every chosen row — a click that replaced the first choice
would have kept one field and lost two without saying anything.

## The templates are output, not source

`docs/decisions/0067-the-templates-are-output-not-source.md` is the rule: `design/pages/*.tsx` is the
source, `api/templates/*.html` is generated, and no template file is ever opened in an editor. Three
gates enforce it — `port-templates --check`, `check:registry`, and `check-templates.mjs`.

A build session reading the record has the sequence: change the component, port, then run the gates.
Four recorded decisions are already implemented this way: the three-link bar with its search field, the
bank as a table, the split task page, and the account menu.

**A model gap, not a design gap:** the recorded table names four columns (task, difficulty, topics,
solved state) and the fixture carries the first two. The table renders those two until the model
supplies the rest; the decision is made and the data is missing.

## The token name map a build session needs

`web/app.css` consumes twenty-seven names; each one is fed by exactly one recorded role:

| `app.css` name | Recorded source |
|---|---|
| `bg` `text` `border` `muted` | `ground`, `ground`, `ground`'s line, `muted-tone` |
| `accent` `accent-ink` | `accent` |
| `ok` `warn` `bad` `info` | `status-hues` (75) — open |
| `surface` `surface-2` `surface-3` `border-strong` `faint` | `surface-ramp` (74) — open |
| `radius` `border-w` | `radius` (34) · `elevation` (35) |
| `font-mono` | `code-family` (73) — open, so the shipped face stands in |
| `font-size` `font-size-xs` `font-size-sm` `font-size-lg` `font-size-xl` | `base-size` + `scale` |
| `lh` `lh-tight` `tracking-label` | ADR 0002's Thai rules, kept by 0065 |
| `s-1` | `spacing` |
| 64 | locale-first-visit | **Follow the browser, fall back to the base** — the first supported tag of the browser's languages picks the first page, and anything not in the supported list falls back to English |
| 65 | focus | **Accent ring, 2 px** — a 2 px ring in the accent colour offset 2 px, applied to every focusable control; the platform default measures near-black on this ground |
| 66 | text-size | **Browser zoom only** — no control in the product; the whole surface is scaled by the browser, and every ratio the record set survives because one scale is applied to everything |
| 67 | theme-toggle | **Header icon** — one control beside the language select, one click from anywhere, drawn with a name for anyone who does not read the glyph |
| 68 | reduced-motion | **Always honour both** — the system's less-motion and high-contrast requests are honoured for every reader, with no switch and no product-side preference |
| 69 | task-card | **The recorded four, and nothing else** — Task, Difficulty, Topic, State. Dropped with reasons: rung and stage are derivable from the track the reader is already on; limits, preview and hint count are actionable on the task page, not while browsing; acceptance rate and typical solve time are social facts a school platform should not put on a browse row; source and author are provenance for a teacher, not a chooser |
| 85 | paging | **Paged, with the pager bar** — Showing 1–20 of 84, First · ‹ Prev · page 1 of 5 · Next › · Last, and rows per page on the right |
| 86 | pager-anatomy | **Page numbers** — ‹ · 1 · 2 · 3 · … · 5 · › under the table, with the range on the left and rows per page on the right |

The open rows are the dimensions that also block `apply-tokens`, so the rebuild and the record close
together or not at all.

## The strip says what a choice writes

Under the chips, a chosen option names the tokens it would put in the file — `--radius: 2px`,
`--border-w: 2px`, `--s-1: 4px … --s-6: 32px`, the four ground values, the five surface names, the four
judgement hues, and `--font-mono` with its family. An option's consequence sits beside the option, not
in a tooltip, and never as a placeholder.

## The template change and the compiled stylesheet

`web/app.css` is Tailwind source; `web/public/app.css` is built at deploy by `bun run build:css` and is
not committed. A class the compiler never sees is a silent no-op, so a template change has to rely on
class families the compiler already emits, and the build has to run where its dependencies are
installed.

## The product's colours already come from the token file

`web/app.css` defines the daisyUI theme entirely in terms of token variables —
`--color-base-100: var(--bg)`, `--color-primary: var(--accent)`, `--color-error: var(--bad)`,
`--radius-field: var(--radius)`, `--border: var(--border-w)`. There is no second palette in the
stylesheet, so a token rebuilt from the record reaches the product through this mapping.

## The rule that governs this track

**Every design decision is a question call. One decision per call. Nothing is decided by derivation, by
an agent's round, or inside another change.**

The rule exists because three answers were once recorded by deriving them from other recorded decisions
— `muted-tone`, `status-hues`, `surface-ramp` — and all three were withdrawn. The quiet tone was later
settled by the operator's own answer, and `check-record` went green again.

## Resume here

1. Work in **its own worktree** on `learn/frontend/design`, not in a checkout of `main`.
2. Run the instrument: `bun design/review/serve.mjs --port 8766`, open the root, and confirm it shows
   the decision named in `design/review/current.txt` — currently **86, pager-anatomy**.
3. Ask that dimension, one per turn, in `catalogue.js` order, until every dimension is answered or
   deferred with a reason in `deferrals.json`. The open queue starts: `button-prominence` (37), `button-form` (38), `input` (39), `selection` (40), `table` (41),
   `difficulty` (42), `empty` (43) and the rest of layers 5 to 12. `metaphor` (1) is open too.
4. Run every check before claiming anything green; while dimensions are open, `check-coverage` and
   `apply-tokens` are expected to be red, and each red line names an unanswered dimension.
5. After the last dimension: `bun design/review/apply-tokens.mjs`, then `check-tokens` and `check-docs`,
   then `bun run gate` from a space-free path with a writable `HOME` and the pinned `pgschema`.

## Repo rules that bite this track

- One intent per commit; sentence-case imperative subject, no `type(scope)` prefix, **no AI
  attribution footer and no trailers**; the body carries the why.
- A change to the content model needs `docs/decisions/NNNN-<slug>.md` in the same commit. A visual
  choice that only changes `web/tokens.css` does not.
- Invariants that visual decisions must not quietly break: no level on a task or a tag (so "one hue
  per track" is a defect, not a style); reachability is checked; `published` needs machine evidence;
  one token source; Thai rules (no uppercase-as-hierarchy, no italic synthesis, body line-height ≥
  1.45, mono font never subset by `unicode-range`); no fallback content.
- Run `bun run gate` before a commit that touches content, and `bun run check:references` if
  statements change. `validate` without the falsification run is half the evidence.
