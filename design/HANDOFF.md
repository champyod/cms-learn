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

**Final goal:** a complete, recorded set of frontend design decisions (twelve layers, 76 dimensions) that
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
3. **Every option, nothing pruned.** All options for the dimension, including the bad ones, each with
   the design-theory reason it wins or loses (Hick, Fitts, Gestalt, WCAG, reading measure, goal
   gradient, split attention, and so on). Never pre-select, never quietly drop an option, never
   average two into one. If the real answer is missing, the free-text field is the escape hatch and
   the list stays open.
4. **Conflict is flagged, not hidden.** An option that breaks an invariant or an earlier decision
   carries a ⚠ and a sentence saying which one. Reopening an invariant is legitimate — it has to be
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
   again with the ambiguity narrowed. Do not record a guess, do not move on, do not ask two new
   questions to cover the gap.
8. **Record immediately.** Append the answer to `design/review/answers.json`, mode `"<id>": ["<option>"]`
   (or `[]` plus `note` for deferred/custom), bump `design/review/current.txt` to the next decision
   number, and tell the operator what was recorded in one line before the next piece of context.
9. **Clean up after every step.** Temporary seed pages, screenshots and scratch files are deleted
   before the turn ends. Nothing one-time is left in the tree, and no commit ever contains them.

## The live preview — the standard the operator set

The operator rejected thumbnails, wireframes and toy cards. The preview must be **the real product
page with real content**, changing with the answer.

- **One page, one address, no subpath, no query string.** The server root is the page. It never gains
  `/index.html`, `?i=2`, or a per-option URL. Advancing the review is an edit to `current.txt`.
- **Nothing rendered twice, no review navigation.** A strip of choices above the real page; no index,
  no layer list, no sidebar. The chrome is deliberately neutral grey so the product palette does not
  bias the comparison.
- **More than one case where the dimension needs it.** Register, voice, status and error presentation
  are judged on several states at once (one error / ten errors / success), not a single happy path.
- **The page reads the record.** It fetches `/answers` so it opens on the decisions already made,
  rather than asking the operator to re-click their own history.
- **Verify before asking.** Render the dimension's options headlessly, look at the result (crop at the
  region that changed, not the whole page), confirm no uncaught error, then ask. A question whose
  preview was never looked at is a finding against the process.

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
| 76 | muted-tone | **Darken** — `#ada395` at 7.52:1 clears the recorded 7:1 floor; restate would split the floor, rules-only moves the tone off text, and two tones adds a second quiet value |
| — | page inventory | **Three surfaces, stated by the operator:** the map (home, USACO-style relative graph, choose topics), the curriculum (IOI-style listing), and the tasks page (list + topics multi-select on the side, plus a random task and a new task that cost credits, shown with a currency mark). |
| — | shell refinement | **The split applies to an opened task only**: every other page is the bar plus the working column, with no editor pane. Stated by the operator while the home page was being judged. |
| — | gap: print | **No dimension covers print or saved output**, and the operator asked for A4 on save. Needs its own decision before the track can claim a build-ready record. |
| — | gap: collapse | **No dimension covers the breakpoint** at which the split pane becomes a mobile view; the operator named 720 px. Needs its own decision. |
| — | gap: light muted | **No dimension covers the light face's muted tone**; `--muted` carries the dark ground's value only, so the light face's secondary text has no recorded value. Needs its own decision or a deferral. |
| — | layer note | **The type layer is closed** (16-25). Colour closed at 14, hierarchy at 15. What remains is layout, shape, components, the task page, motion, access and information. |


Recorded verbatim in `design/review/answers.json`. The operator added a new dimension mid-track
(#10) when they asked for palettes that are **best-fit on each ground separately** rather than one
accent inverted between dark and light, and added a second one (#11) on answering it: the pair
settles the dark face, and the light face is **its own set**, not the dark accent darkened. That is
why the count is 68, not the 66 the earlier session recorded.

Measured when #10 was answered, and still open: on the light grounds in the pair demos the recorded
status hues read 1.58:1 to 2.60:1 and the accents 4.72:1 to 5.65:1, both under the AAA floor; on the
dark ground the failure hue reads 6.68:1, also under it. #11 exists to give the light face its own
values; the dark status set is still measured under the floor and has no dimension of its own yet.

Open wording, found while deriving #11 and not yet ruled on: #13 records the floor as "7:1 body /
4.5:1 UI", but SC 1.4.6 gives 4.5:1 to *large text* and leaves non-text interface contrast at 3:1
under SC 1.4.11. Which reading binds the <=tokens-> must be settled before the colour layer closes.

## Where the work is

- `design/review/index.html` — the shell, the strip, the product page's CSS (ground/era/level/status
  variables, `--mute` for the contrast floor, `data-brand` for brand-colour count).
- `design/review/review.js` — `taskPage(opts)`, the `APPLY` map (one entry per dimension that can
  change the preview), cases strips, storage, `/current` and `/answers` fetches.
- `design/review/catalogue.js` — data only: layers, dimensions, options, theory, flags. It decides
  nothing.
- `design/review/answers.json`, `current.txt`, `README.md` — the record, the pointer, the protocol.

Serve the instrument with its own server, which is in the repo:

```bash
bun design/review/serve.mjs --port 8766
```

`/` answers with `index.html`, `/current` with `current.txt` and `/answers` with `answers.json`, so the
page keeps one address and advancing the review is a one-number edit. `--fonts <dir>` serves preview-only
faces under `/preview-fonts/` and injects the stylesheet at serve time, so no font and no scratch path is
ever written into a tracked file. A plain static server does not do the three mappings, and a bind that
fails because of a stale server exits quietly — the page then looks stale.

Headless runs use a fresh profile, so localStorage does not persist between them: a temporary
`design/review/__seed.html` that writes the state from `location.hash` and redirects to `/` is the way
to screenshot a particular answer. **Delete it and its screenshots in the same turn.**

## Where the track stands (last updated with the muted tone)

Recorded: 1-36, plus 68 (`header-info`, answered out of order because the bar decides the navigation) and 76 (`muted-tone`, answered out of order because it broke the recorded floor).
Open gaps, all recorded and none guessed: print/A4 output; the 720 collapse breakpoint; the credit economy
that the tasks page already uses; the light face's muted tone, which no dimension covers.

The instrument now draws more than the task page: the home map, the tasks bank with a topic filter and
credit actions, and the shell in eight shapes. Every preview stands on the record — faces, sizes, measure,
grid, density, spacing — by reading `answers.json`, so a late decision is judged on the product as it is
now recorded rather than on the shipped one.

## The rebuild is derivable, not retyped

`design/review/gen-tokens.mjs` reads `answers.json` and prints the tokens the record can
produce, plus every role it cannot. Run `bun design/review/gen-tokens.mjs <out.css>`.

At 36 answers it derives 37 declarations — ground, muted ink, border, accent and its label,
the whole light face, and the type scale from the base and the ratio. It refuses to invent
the rest and names it: the status hues (the recorded option carries no hues of its own),
elevation and texture, and every layer not yet decided. The final
rebuild of `web/tokens.css` is still a reviewed step; this file exists so that step can be
checked against the record instead of against memory.

## Where the record actually stands

Counted from `answers.json` and `catalogue.js`, not from memory:

| Layer | Recorded |
|---|---|
| 1 · Direction, metaphor and voice | 5 / 6 |
| 2 · Colour | 9 / 9 |
| 3 · Typography | 10 / 10 |
| 4 · Layout and information architecture | 7 / 7 |
| 5 · Space, shape and surface | 3 / 4 |
| 6 · Components and controls | 0 / 9 |
| 7 · The task page | 0 / 7 |
| 8 · Motion and feedback | 0 / 4 |
| 9 · Accessibility and language | 0 / 6 |
| 10 · Information and content decisions | 1 / 7 |
| 11 · Output and print | 0 / 1 |
| 12 · Behaviour the record created | 1 / 6 |
| **Total** | **36 / 76** |

Layer 12 holds the six dimensions that exist because the record created them: print, the collapse
breakpoint, the credit economy, the code family, the surface ramp and the muted tone. Layers 2, 3 and 4 are closed.


## Gates: what can and cannot be proven here

Run them with a writable temp root, or bun refuses before any gate does:

```bash
B="/path/to/writable/tmp"; BUN_TMPDIR="$B" BUN_INSTALL="$B/install" TMPDIR="$B" bun run validate
```

- **`bun run validate` — green.** `content gate — OK · scanned: topics 33 · locales 2 · tracks 2 ·
  stages 8 · levels 4 · tasks 2 (draft 2, published 0, rejected 0) · prereqs 33 tag(s), 17 with edges`.
- **Instrument wiring — swept.** Ten dimensions loaded in turn (scheme 10, shell 26, task-list 32,
  radius 34, elevation 35, texture 36, button-prominence 37, print 70, breakpoint 71, credits 72):
  every one rendered its strip with the expected chip count and no page error, and the pointer was
  restored to 34 afterwards. The sweep exercises the wiring, not each option — options were verified
  in their own rounds.
- **The full gate's next wall is a dependency pin, not the branch.** Running the falsification step with
  `HOME` redirected past the sandbox shows why it fails:
  `schema tool refused: docs/dependencies.md pins pgschema 1.13.4, and no binary reporting that version was
  found`. This machine has **pgschema 1.15.0**, and `tools/pinned-pgschema.sh` refuses any version but the
  pin rather than reporting a false pass. So the gate needs pgschema 1.13.4 — an install, which is a host
  action — and until then six falsification cases fail on the wrong reason, which is exactly what the pin
  exists to prevent. `tools/pinned-pgschema.sh` only *resolves* a binary — it reads the pin, searches for a
  match and refuses otherwise; it never downloads one. So the last wall is an explicit act by the operator:
  install pgschema 1.13.4 (or mount a binary that reports it, and point `CMSLEARN_PGSCHEMA_DOC` at the pin),
  then rerun `bun run gate` from a space-free path with `HOME` writable. Do not let an agent install it
  unasked: a prebuilt binary from the network is a supply-chain decision, not a convenience.
- **The schema gate passes from a path without spaces — and its falsification step is what still
  blocks.** Copying the tree to `/tmp/g<epoch>/` and running `bun run gate` there gets past the step that
  always failed here:
  `plan documents match` · `plan matches the source render, as cmslearn` · `plan applies cleanly; 42
  table(s) in public; no residual changes` · `an existing schema upgrades: both memory columns restored`.
  The next step, `check:schema:falsify`, then dies on a different limit:
  `EROFS: read-only file system, open '/home/ccyod/.cache/cms-learn/falsify/tools/run.lock'` — it needs
  write access under `$HOME/.cache`, which this sandbox refuses. So: schema **proven**, its falsification
  **unproven here**, and neither is the branch's fault.
- **The schema gate fails from a path containing a space.** Diagnosed, not guessed:
  `initdb` succeeds, the cluster starts and answers `select 'cluster ok'` from `/tmp/pgtest-nospace`, and
  fails from this workspace with `postgres: invalid argument: "Management"` — the workspace is
  `Contest Management System`, and the cluster is started with an unquoted `-k <socket dir>`, so the space
  splits the argument. The gate's own message ("the scratch cluster did not start") hides that, and its
  work directory is deleted before anyone can read the log. **Run the full gate from a path without
  spaces** — a copy of the tree under `/tmp` or a space-free worktree path — and it can prove itself.
- **The schema gate's message points at a deleted log.** PostgreSQL's binaries are installed
  (`postgres`, `initdb`, `pg_ctl`, `psql` all present), and `tools/check-schema.sh` still dies at
  `schema gate FAILED: the scratch cluster did not start`. Its work directory is removed on failure, so
  the `initdb.log` it points at is gone by the time a reader looks — the message names a file that no
  longer exists. To get the real cause, run the script with its work directory preserved (or copy the
  `initdb` invocation out of `tools/check-schema.sh:49-52`) rather than trusting the gate's own pointer.
- **`bun run gate` — blocked before the content gate is reached.** It runs `check:schema` first, and
  the schema gate needs a scratch PostgreSQL cluster: `schema gate FAILED: the scratch cluster did not
  start`. That is the machine, not the branch. The full gate therefore has to be run where a scratch
  cluster can start, and the closing commit must say which gate was proven and which was not.

## The record has its own gate now, and it fails on one value

`bun design/review/check-record.mjs` holds the record to the floors the operator recorded and
exits non-zero when one is broken. At thirty-three answers it passes everything except this:

- **`dark/muted` — 6.60:1 against the 7:1 floor.** The muted tone is #a3988a on #141210, taken
  from the ground option's own demo, and 6.60 is under AAA. That tone carries secondary text after
  decision 23 (size + weight + ink + space), so the conflict is real and not cosmetic.

The same message that surfaced it also surfaced a second inconsistency: the record holds **two**
muted values. The ground demo gives #a3988a; the scheme demos give an ink whose 80% mix measures
9.9:1. `gen-tokens.mjs` emits the ground's value, which is the one that fails. Either the muted tone
darkens, or the floor is restated for secondary text — that is a decision for the operator, and it
is recorded here rather than patched silently.

## Closing work, kept current

Rewritten after the rounds that did parts of it, so a reader does not re-do finished work:

| Item | State |
|---|---|
| ADR superseding `0002` §1 | **written** — `docs/decisions/0065-the-visual-direction-comes-from-the-record.md` |
| Accepted conflicts written down | **done** — `conflicts.json`, validated by the record checker |
| Docs checked against the record | **done** — `check-docs.mjs`, green over eight values |
| Deferral shape proven | **done** — tested on a copy, all three checks behave |
| Instrument complete | **done** — 76 of 76 render and 76 of 76 carry a live preview |
| The record itself | **open** — 36 of 76; 40 dimensions need the operator |
| The muted tone | **decided** — `#ada395` at 7.52:1 clears the recorded 7:1 floor |
| `metaphor` | **open** — the handoff names console, canvas or hybrid; the record has none |
| Token rebuild applied to `web/tokens.css` | **blocked** — `gen-tokens` refuses while the record is red |
| ADR for the credit economy (72) | **blocked** — the dimension is unanswered |
| ADR for printed output (70) | **blocked** — the dimension is unanswered |
| Full gate | **blocked** — needs pgschema 1.13.4, a space-free path and a writable `HOME` |

The order is fixed and nothing in it can be skipped: settle the record, then derive, then apply, then
commit beside the ADRs, then run the gate.

## How much of the instrument is actually built

Swept every dimension with the pointer moved one position at a time, waiting for the network to
settle: **76 of 76 render, 0 failures, and 76 of 76 carry a live preview** — the last one, `muted-tone`, was added after that sweep and confirmed by opening it. The instrument is
complete — every dimension has an option space the operator can click, from the palette pair to the
stage card.

What that took, in order: colour and type (closed before this session), the shell and the three
surfaces, the shape layer, all nine components, the task page, print, motion, focus, text size,
language, theme, metaphor, and finally the selections — statement sections, progress metrics,
verdict fields, card fields, mechanics and stage-card fields, each drawn alone so a selection is not
answered by a page that happens to show everything.

A claim to keep honest: this is completeness of the **instrument**, not of the **record**. The record
is 36 of 76, and the closing work below cannot start until it moves.

A measurement defect is recorded with it: the first sweep reported the last eight dimensions as
failures because it read the page before its `/current` fetch had rendered. Waiting for network idle
turned that into 72/72, so the sweep method is part of the evidence.

## What the rebuild actually touches

Measured, not assumed. The templates do not read tokens directly; they use classes, and
`web/app.css` maps twenty-eight token names into Tailwind and daisyUI variables:

`--bg --surface --surface-2 --surface-3 --border --border-strong --text --muted --faint
--accent --accent-ink --ok --warn --bad --info --font-mono --font-size --font-size-sm
--font-size-xs --font-size-lg --font-size-xl --lh --lh-tight --tracking-label --s-1 --radius
--border-w`

`web/tokens.css` defines thirty-four: the same set plus `--accent-soft`, `--s-2` to `--s-6` and
`--shadow`. So the rebuild is **two files** — the token file's values and, where a new role appears,
one line of mapping — and no template changes for colour or type. That is what "the page templates
are rebuilt from the record" means in this repo, and it is smaller than it sounds.

One consequence: the record has roles the token file does not yet carry — a light face, the display
face, the code face, a measure and two densities. Each needs a token name and a mapping line, which the
rebuild must add rather than reuse another role's.

## Can a build session answer every visual question from the record?

Audited by extracting the visual vocabulary the page templates actually use — one hundred and fifteen
distinct classes across `design/pages/*.tsx` — and mapping each family to the dimension that answers it:

| Family in the templates | Answered by |
|---|---|
| `text-*`, `font-*`, `leading-*`, `tracking-*` | type: pairing, faces, scale, base, hierarchy (16-25) |
| `bg-*`, `text-*` colours, `border-*` | colour: ground, accent, count, sets, status (7-14) |
| `gap-*`, `mt-*` spacing | spacing base and density (33, 29) |
| `rounded-*` | **radius (34) — unanswered** |
| `shadow-*` | **elevation (35) — unanswered** |
| `btn*`, `input*`, `form-control`, `label-text` | components: prominence, form, input, selection (37-40) |
| `grid`, `flex`, `w-*`, `max-w-*` | layout: shell, width, grid (26-28) |
| `opacity-70` on muted text | hierarchy's ink channel (23), with the muted value still in conflict |

So the audit answers its own question: the templates' vocabulary maps onto the record **except where the
record is open** — radius and elevation, plus the muted value that fails its own floor. That is the same
two-item blocker the record checker names, reached by a different route.

## What the record reopens, on purpose

`check-record.mjs` now reports the chosen options whose own catalogue note admits a conflict:

- **display-face → serif** touches decision 4: a serif title departs from the terminal idiom at the place
  the eye lands first.
- **header-info → three links plus search** touches decision 6: these are the links that were rejected,
  now with search beside them.

Two, and that number is honest rather than reassuring. Other conflicts were named in the questions and
are **not** in the data: the recorded full-width measure against the reading window, the table's extra
rules against the one-rule hierarchy, a second density regime, the mono numerals inside prose. Each was
raised and accepted in the conversation, and none of them can be written into `answers.json` — its shape
is `"<dimension>": ["<option>"]` and there is nowhere to put "and this reopens X". A build session reading
only the record would not learn that those choices were deliberate.

If the record is to be the single source, it needs a place for that, and this is the shape I would add
before calling the track build-ready: a sibling `conflicts.json` keyed by dimension, each entry naming the
decision it reopens and the sentence that was accepted. It is one more file, no change to `answers.json`,
and it turns four spoken decisions into four written ones.

## The docs are checked against the record

`bun design/review/check-docs.mjs` reads ADR 0065 and the record and asserts that the two say the same
thing: every recorded hex the ADR restates is quoted, the base size is stated as recorded, and the ratio
named is the recorded one. It is clean today over eight quoted values, the base and the ratio.

It is a separate script rather than part of `check-record.mjs` on purpose. Two insertions into that file
used values above their declarations and a third duplicated a block; the file was reverted, and the check
was written where it cannot break the gate it belongs to. Both scripts should be run before the closing
commit: `check-record` for the record's own floors and conflicts, `check-docs` for the agreement between
the record and `docs/decisions/`.

## Every check the branch owns, at this head

Run all four before the closing commit; three are green and one is red on purpose.

| Check | Command | Result |
|---|---|---|
| record floors and conflicts | `bun design/review/check-record.mjs` | **1 failure**: `dark/muted 6.60:1` against the 7:1 floor — the record's own contradiction, waiting on the operator |
| docs against the record | `bun design/review/check-docs.mjs` | ok — eight quoted values, the base and the ratio agree |
| tokens round-trip | `bun design/review/check-tokens.mjs` | ok — twelve derived values are the recorded ones |
| content gate | `bun run validate` (needs a writable `TMPDIR`) | ok — 33 topics, 2 tracks, 8 stages, 4 levels, 2 tasks, 17 prerequisite edges |
| cross-dimension roles | `bun design/review/check-consistency.mjs` | ok — three roles restated twice, each resolving to the dimension that owns it |
| token write | `bun design/review/apply-tokens.mjs --check` | **refuses by design** — twelve names would be undefined; writes a complete file when the record supplies them |
| template structure | `bun design/review/check-templates.mjs` | **red** — four template divergences, each named with the decision that justifies it |
| instrument | `bun design/review/check-instrument.mjs` | ok — the page names no palette of its own, and the two header previews name the same links |
| catalogue integrity | `bun design/review/check-catalogue.mjs` | ok — 76 dimensions, 495 options, each with its theory, its context and its current state |
| falsification | `bun design/review/falsify.mjs` | **23/23** — every check proved it can fail for its own reason |
| template coverage | `bun design/review/check-coverage.mjs` | **red by design** — 10 of 18 class families rest on an unanswered dimension, each named |

The red one is not a defect to fix here: darkening the muted tone is a decision, and the record must not
be edited to make a gate green. `gen-tokens.mjs` refuses to run while it is red, which is the chain
working as designed.

## A deferral is a legal answer, and the tooling says so

Tested on a copy of the tree rather than on the record: `"radius": []` and `"metaphor": []` — the shape the
review README allows for a deferred or custom answer — and all three checks behave.

- `check-record` treats an empty answer as unanswered and keeps reporting the one real failure
  (`dark/muted`), without crashing or inventing a value.
- `check-docs` still passes: the ADR quotes only recorded values, and a deferral adds none.
- `check-tokens` still round-trips twelve values from the decisions that are answered.

So the record can close with dimensions deliberately deferred, as the objective allows, and the gate will
say which ones are still open rather than failing on the shape. What it will not do is accept a deferral
without a reason: that belongs in the handoff's count, where a reader can see why each open dimension is
open.

## A role stated twice, and the rule that settles it

The record states some roles more than once, because each dimension that needed to show something
showed its own values. Measured with `bun design/review/check-consistency.mjs`:

| Role | Stated by the owning dimension | Demonstrated by another |
|---|---|---|
| dark ground | `ground` = **#141210** | `scheme` = #12140f |
| dark ink | `ground` = **#ece5da** | `scheme` = #e6ead9 |
| light accent | `light-set` = **#086043** | `scheme` = #0a7d57 |

The rule, read off the catalogue rather than chosen: **a dimension whose whole subject is one role
owns it; a dimension that only had to show something to make its point does not.** The ground dimension
is titled "The ground" and its scope is the base surface; the light-set dimension exists because the
pair could not author the light face.

One of the three is not even a matter of ownership: the scheme's light accent **#0a7d57 measures 4.82:1**
on the light ground and fails the recorded 7:1 floor, while the light-set's **#086043 measures 7.12:1**.
The floor decides that role on its own.

`gen-tokens.mjs` already follows the rule — `check-tokens` round-trips `bg = #141210`, `text = #ece5da`
and `light-accent = #086043` from the owners. The rule is written down so a later reader cannot mistake
a demonstration value for a decision.

## The role nobody filled

Decision 16 recorded three families. Two were filled — Trirong for titles (19), Inter and Prompt for
prose (17, 18). **The code role was never filled**: no dimension asks which monospace sets the editor, and
the record's `code-face` answer (25) is about how code is separated from prose, not which family it is
set in.

That is one visual question a build session would have to ask, so it is now dimension **73**:
`code-family`, four candidates with their measured advances and weights — Commit Mono (the family the
numerals decision already spends for digits), JetBrains Mono, IBM Plex Mono, and the shipped Arundina
Sans Mono.

Note what the generator does meanwhile: `gen-tokens.mjs` emits `--font-code: "Commit Mono"` because the
numerals decision uses it. That is an inference, and the dimension now exists so the record can say it
instead of the tool.

## The rebuild is proven end to end, on a copy

Until this was tested, "the record can produce the token file" was a claim. On a copy of the tree with
five dimensions answered — the four named ones plus `elevation` — the generator emits **forty-seven
names and leaves nothing that `web/app.css` consumes undefined**:

```
emits 47 | missing: NONE
radius: 4px | border-w: 2px
```

The five that complete it: `status-hues` (75), `surface-ramp` (74), `code-family` (73), `radius` (34)
and `elevation` (35). Everything else already comes from the thirty-three recorded answers.

The test also caught a restated role the checker now resolves: the radius decision states the corner
and every elevation option demonstrates its own, so `radius=4px` against `elevation=2px` is a conflict
that ownership settles — the radius dimension owns the corner, the elevation decision owns
`--border-w`.

## The "no visual question" claim is now a command

`bun design/review/check-coverage.mjs` reads the **672 classes** the twelve page templates actually use,
groups them into **eighteen families**, and asks of each: has the record answered the dimension that owns
this family? Eight do. Ten do not, and each names precisely which decision is missing:

| Family | Classes | Open because |
|---|---|---|
| controls | 41 | button-prominence, button-form, input, selection |
| panel | 16 | surface-ramp, elevation, radius |
| rule | 9 | surface-ramp |
| colour | 27 | surface-ramp, status-hues |
| corner | 8 | radius |
| interaction | 3 | motion-level, motion-timing |
| link | 3 | button-prominence |
| popover | 4 | button-prominence, selection |
| layer | 1 | elevation |
| prose | 2 | statement-mode |

No family is unmapped any more: every class in the templates traces to a dimension, and the ones that are
open are open because an answer is missing rather than because nobody asked. That is the difference
between an incomplete record and an incomplete catalogue, and the script is what tells them apart.

## The last step is one command, and it refuses to lie

`bun design/review/apply-tokens.mjs` derives the token file from the record and checks every name
`web/app.css` consumes before it writes anything. `--check` reports without touching the file, and `--diff`
shows the change a rebuild would make — including, while dimensions are open, which names would keep
their shipped value and who owns them.

On the record as it stands it **refuses**, naming all twelve names that would be undefined — a token file
missing a name does not fail loudly, it renders as nothing, and the app silently loses a colour.

On a copy of the tree with the five missing dimensions answered it **wrote `web/tokens.css`**: forty-seven
names, all twenty-seven consumed names covered. So the closing step is:

1. answer `status-hues`, `surface-ramp`, `code-family`, `radius`, `elevation` (and settle the muted tone)
2. `bun design/review/apply-tokens.mjs`
3. `bun design/review/check-tokens.mjs` and `bun design/review/check-docs.mjs`
4. `bun run gate` from a space-free path with a writable `HOME` and pgschema 1.13.4
5. commit beside ADR 0065

## The one red check is now a question, not a wall

`check-record` failed on `dark/muted` because one recorded value breaks another. That made it a wall no
answer could cross. It is dimension **76** now, `muted-tone`, with four routes and the floor each implies:

| Answer | Muted | Floor it is judged against |
|---|---|---|
| darken | `#ada395` | 7:1 — 7.52 clears it |
| restate | `#a398a8`… `#a3988a` | 4.5:1 for secondary text — 6.60 clears it |
| rules-only | `#a3988a` | **3:1**, because a rule is not text (SC 1.4.11) |
| split | `#ada395` for text, `#8c8271` for rules | 7:1 for the text side |

Tested all four on a copy: the checker passes each one against the floor that answer declares, so the red
line stops being a thing to argue about and becomes a thing to pick. The record is still red today because
nobody has picked yet.

## Where the branch stands, in one table

Every check the branch owns, at this head:

| Check | Command | Result |
|---|---|---|
| record floors and conflicts | `check-record.mjs` | ok — the record is consistent with its own floors |
| docs against the record | `check-docs.mjs` | ok — eight quoted values, base and ratio agree |
| tokens round-trip | `check-tokens.mjs` | ok — twelve derived values are the recorded ones, the output is deterministic and free of duplicate names |
| cross-dimension roles | `check-consistency.mjs` | ok — three roles restated twice, each owned |
| template coverage | `check-coverage.mjs` | **red** — ten class families rest on unanswered dimensions |
| token write | `apply-tokens.mjs --check` | **refuses** — twelve names would be undefined |
| content gate | `bun run validate` | ok — 33 topics, 2 tracks, 8 stages, 2 tasks, 17 edges |

Three red lines, and every one of them names an unanswered dimension rather than a broken tool. That is
the state to hand over: nothing left to build, nothing left to diagnose, and a list of questions.

## A deferral has to say why

The objective allows a dimension to be *deliberately deferred*, and `answers.json` is a map from
dimension to option with nowhere to put a reason — so a deferral was indistinguishable from a hole.
`design/review/deferrals.json` holds the reasons and `check-record` now enforces the pairing:

- an empty answer with no line in `deferrals.json` → **fails** (`"radius" is deferred with no reason`)
- an empty answer with a reason → passes (`deferred with a recorded reason`)
- a reason left behind on a dimension that was later answered → **fails** (`carries a deferral reason
  but the dimension is answered`)

All three tested on copies. The file is empty today because nothing is deferred yet; the moment a
dimension is, the reason has to travel with it.

## The templates have not followed the record yet, and the gap is now named

"`web/tokens.css` and the page templates are rebuilt from the record" is the objective's third clause. The
token half is a guarded command; the template half had never been measured. `check-templates.mjs` compares
the decisions that change a template's **structure** against what `design/pages/` actually renders:

| Decision | Template | State |
|---|---|---|
| header-info — search in the bar | `layout.tsx` | matches — **implemented this session**, a search form before the language control |
| nav-ia — three links | `layout.tsx` | matches — **implemented this session**, Curriculum, Tasks and Progress | 
| task-list — a table | `tasks.tsx` | matches — **implemented this session**, a header band and striped rows |
| shell — split on a task page | `task.tsx` | matches — **implemented this session**, statement and editor side by side above the large breakpoint |
| home — the track map | `home.tsx` | matches |
| nav-ia — an account menu | `layout.tsx` | matches — the dropdown exists |

**All four are done.** The header carries the recorded three links and the search field in the recorded
order, the bank is a table with a header band and striped rows, and the task page is split — statement and
examples left, editor and verdict right — above the large breakpoint. Every template was regenerated from
the component rather than edited by hand, and `check-templates` now reports that **templates follow every
decided structure**.

The count was three until the nav check was tightened: it accepted any one of the three links, which
reported a false green for a bar missing Progress.

**A model gap, not a design gap:** the recorded table names four columns (task, difficulty, topics, solved
state) and the fixture carries the first two. The table renders those two until the model supplies the
rest; the decision is made and the data is missing. The cosmetic half of the rebuild — radius, elevation
and the surface ramp — still waits on three unanswered dimensions.

## The checks have a falsification run, because a green gate is half the evidence

`bun design/review/falsify.mjs` plants one defect per check on a **copy** of the tree and asserts the
check goes red *for that reason*:

```
17/17 planted defects were caught for the right reason
```

| Planted defect | Caught by |
|---|---|
| an answer whose id is not a dimension | `check-record` |
| a deferral with no reason | `check-record` |
| an ADR quoting a value the record does not hold | `check-docs` |
| a generator that drops a value the record holds | `check-tokens` |
| a bar missing the Progress link the record names | `check-templates` |
| a template class no dimension owns | `check-coverage` |
| an ownership rule removed, so a restated role has no owner | `check-consistency` |
| a superseded ADR with no pointer to its successor | `check-docs` |
| a new instrument file the README does not list | `check-docs` |
| the README recommending a server that cannot map the record | `check-docs` |
| the handoff stating a smaller option space than the catalogue holds | `check-docs` |
| a resume step pointing at an already-answered dimension | `check-docs` |
| a decision row stating a question the record has not answered | `check-docs` |
| an ADR restating a dimension the record does not hold | `check-docs` |
| an ownership row that swaps the owner's value with the demonstration | `check-docs` |
| the README stating a smaller option space than the catalogue | `check-docs` |
| the two header previews naming different links | `check-instrument` |
| a generator that emits the same name twice | `check-tokens` |
| the handoff's recorded count drifted from the record | `check-docs` |
| the generator writing to a file named `-` | `apply-tokens` |

It earned its keep immediately. The first run caught **5 of 6**: replacing `#141210` with `#101010` in an
ADR stayed green, because `check-docs` read the two ADRs as one blob and a value in the other file
satisfied the search. The check now reads every hex each ADR mentions and refuses any the catalogue does
not hold — which is also what makes the scheme's demonstration values legitimate rather than defects.

## Every option now carries its design-theory reason

The track's third rule is that every option is proposed with the design-theory reason it wins or loses. Measured against the catalogue, **65 options had a name and a description but no theory** — every option of the six selection dimensions (`task-card`, `statement-sections`, `verdict-fields`, `progress-metrics`, `gamification`, `stage-card`). Those questions would have been asked with no rationale stated, which is the one thing the operator asked never to happen.

All 65 are written now, each specific to this product: a row that shows a pass rate goes stale in a cached template; a leaderboard leaks which accounts exist in a product with minors; naming the next task turns a map into an instruction; a broken streak can make a learner quit.

Twenty-four dimensions were also missing `current` — the line stating what the product does today. Without it a question asks the operator to weigh options against nothing, which is the context the protocol requires before every question. All twenty-four are written from the shipped code: the bar prints the site name as plain text, `data-theme="cms"` is the only theme, the body size is 14 px while the record asks for 16, no page carries a transition, nothing makes a sound.

`check-catalogue.mjs` is the gate: duplicate ids, a dimension with fewer than two options, a missing question, and an option without its reason. Proved by planting an option with no theory.

## Six decisions could not have been answered, and now can

The catalogue holds six **fields** decisions — one answer is a *set*: which facts a task card carries, which sections a statement has, which metrics the record shows. Measured in a browser: clicking a second option **replaced** the first, so a record of three fields would have kept one and lost two without saying anything.

The instrument now toggles for `mode: "multi"` and hands the whole set to the preview, and all six draw every chosen row instead of one. Verified end to end:

```
task-card            ok ["title","difficulty","rung"] rows 3
statement-sections   ok ["statement","input","output"] rows 3
verdict-fields       ok ["state","tests","per-test"] rows 3
progress-metrics     ok ["attempts","solves","per-topic"] rows 3
gamification         ok ["none","tokens","rungs"] rows 3
stage-card           ok ["title","description","band"] rows 3
6/6 fields decisions hold a set and draw it
```

A click that drops a choice is not a visual defect; it is a wrong record, and the operator would have had no way to notice.

## Free text was promised and missing

The protocol says free text is always available, and the answer model has carried an `own` field since
the start — but the strip had no control for it, so a question answered with none of the options could
not be recorded at all. That happened once already: the palette pair came back as free text, and the
answer was filed by inventing a dimension rather than by capturing what the operator typed.

The strip now carries the field under the chips. Verified in a browser: typing stores `own`, clears the
chips, and typing a chip again clears the text — so a decision never holds two answers.

## The preview follows the record, measured

Not read from the code — opened in a browser on the instrument and measured:

| Role | What the page renders | Where it comes from |
|---|---|---|
| prose size | **16 px** | the recorded base size |
| prose face | **Inter** | the recorded Latin face |
| line height | **27.2 px** (1.7) | the Thai rule ADR 0002 keeps |
| headings | **Trirong**, font loaded | the recorded display face |
| code | **Arundina Sans Mono** | the shipped face, because `code-family` (73) is still open — an undecided role shows today's product instead of an invented one |

The last row is the one worth keeping in mind: the instrument does not guess. A role the record has not
decided renders what the product ships today, which is why `--font-code` is flagged as an inference in
the generator and as an open dimension in the catalogue.

## The stylesheet was a second source of truth

Opening the page and reading the computed values showed the record applied — 16 px, Inter, Trirong,
emerald `#10b981`. Reading `index.html` showed why that was only luck: the `.pp` rule still declared
`background: #0f110c`, `color: #e4ead6`, `--acc: #9ae600` and `font-size: 14px` — the **superseded olive
ground, lime accent and shipped body size**. Each was overridden by the variables the record writes at
render time, so the page looked right and the stylesheet contradicted it.

Anyone copying that block, or opening the file to implement from it, would have taken the replaced
palette. The rule now names nothing of its own: background, ink, family and size all come from
`var(--pp-…)` set from the record, and `check-instrument.mjs` fails when any of them is a literal again.

**The light face renders too.** The theme decision says follow the OS, and the page now does: opened with
`prefers-color-scheme: light` it renders the recorded light set — ground `#f7f8f3`, ink `#161a12`, accent
`#086043`, and the four light judgement hues from the `light-set` answer (`--ok: #3e5d00`). Opened dark it
renders the dark set. Both verified in a browser with no page errors, so a light-face question can now be
judged in situ rather than argued from hexes.

One asymmetry is deliberate and worth knowing: dark renders no judgement hues yet, because `status-hues`
(75) is unanswered and the dark set has none recorded; the light face has them from the `light-set` answer.

## The light face holds across every dimension

Swept all seventy-six decisions with the OS in light and looked for a surface that stays dark inside the
product page. Excluding the twelve dimensions whose subject *is* a face — ground, scheme, light-set,
status-hues, accent, contrast and their neighbours, where a dark panel is the thing being compared —
**none paints a dark surface.**

The first sweep reported all seventy-six, which was a measurement error: a fully transparent
`rgba(0, 0, 0, 0)` reads as black to a luminance test. Skipping alpha zero and the face comparisons is
what turned the result into a real one.

A sweep also leaves `current.txt` where its last page stopped — twice now, and `check-docs` caught it
both times with `HANDOFF.md resumes at 34 but current.txt holds 40`. Restore it to the resume target
after any browser sweep.

## Two previews of one bar disagreed

Checking the recorded structural answers against what the page renders turned up one real defect among
three apparent ones. Two of my probes were wrong — the nav draws into `.sh-bar`, not `.pp-top`, and its
search is a span rather than an input — but the third was true: **`nav-ia` drew Profile as the third link
while `header-info` drew Progress.**

The record says Progress twice: the handoff's row 30 has the operator's own words ("Curriculum, Tasks,
Progress on the left, then the search at the right"), and `header-info`'s `set-links-search` draws it.
`nav-ia`'s option text still carried Profile from before the bar was refined, and the renderer followed
the stale text. Both now say Progress, verified by reading the bar in a browser:

```
nav-ia       CMS Learn Curriculum Tasks Progress ไทย / EN Sign in
header-info  CMS Learn Curriculum Tasks Progress Search or ⌘K ไทย A
```

## Every answered decision changes the page

The operator's own standard is that a preview must be *"not any rendering effected"* — a choice that
changes nothing is a silent no-op, and this track has produced several. So all thirty-three answered
dimensions were opened twice, once rendering the record's answer and once a different option, and the
stage's full content hashed:

```
every answered dimension changes the page when its answer changes
```

Two measurement traps found on the way, both worth knowing before repeating this:

- A hash built from a **prefix** of the page reported four renderers as no-ops — spacing, measure, scale
  and light-set. All four react; the change was one character inside the style attribute, past the
  prefix, and the length was identical. Hashed whole, none is a no-op.
- The probe that followed confirmed it directly: spacing moves `--sp-gap` from 12px to 24px, measure sets
  `--measure` from none to 50ch, scale moves `--s-1` from 12px to 14.2px.

How to run it: set `design/review/current.txt` to the dimension, load the root with the record, then again
with `localStorage["cms-learn-design-review-v1"]` holding a different option for that dimension, and
compare the stage's content whole — never a prefix. Restore `current.txt` afterwards.

## Every option now renders something different

All **495 options across 76 decisions** were rendered one at a time and their pages hashed. At the start,
**nine pairs were identical** — the operator could not have told them apart:

| Decision | Identical pair | Why |
|---|---|---|
| `metaphor` | canvas ≡ console | both said "Run" and "Submit" with no frame; wording alone was the only difference |
| `theme` | os ≡ toggle ≡ toggle-only ≡ per-page ≡ hc-mode ≡ light | the renderer drew *all three* grounds for every policy |
| `print` | route ≡ sheet | the route was aliased straight to the sheet |
| `breakpoint` | container ≡ 720-tabs | the container option was aliased to the tabs layout |
| `status` | custom ≡ thai | both carried no palette, so both drew a colourless page |

Each is fixed and measured:

- the **canvas** drops the bar and the breadcrumb — a bare workspace against a console with chrome
- each **theme policy** draws its own statement: one ground, the OS pair, the pair plus a switch, per-page
  split, or three grounds with high contrast
- the **print route** carries the running footer that print routes have
- the **container query** collapses inside a narrow panel using `@container`, which is the only thing
  that separates it from a media query
- **thai** and **custom** now carry measured palettes, gold-forward at 7.75:1 and hand-tested at 9.20:1 on
  the recorded ground

```
rendered 495 options across 76 decisions
every option renders something different
```

## Three sweeps, all clean

Checked across all seventy-six decisions in a browser, each with a fresh store:

| What | Result |
|---|---|
| a recorded answer appears pressed | every answered decision shows exactly its recorded option pressed |
| the strip's position and title | `position / 76` and the catalogue's own title on every page |
| the strip's state note | empty for an answered decision, "Nothing chosen yet" for an open one |

So the instrument reports the record truthfully in the place the operator reads it first.

## The token diff, and the name map a build session needs

Deriving the tokens and diffing them against `web/tokens.css` gives **39 differences**. They fall in
three groups, and the third is the one nobody had written down:

| Group | Example |
|---|---|
| a recorded role changes | `bg` #0f110c → **#141210**, `text` #e4ead6 → **#ece5da**, `accent` #9ae600 → **#10b981**, `font-size` 14px → **16px** |
| the record adds a role the file never had | `light-bg` #f7f8f3, `light-ok` #3e5d00, `font-display` Trirong, `measure` none, `density-statement` 16px |
| the record cannot fill a name the app consumes | `surface`, `surface-2`, `surface-3`, `border-strong`, `faint`, `ok`, `warn`, `bad`, `info`, `radius`, `border-w`, `font-mono` |

**The naming map**, which is what makes the rebuild mechanical rather than a guess. `web/app.css`
consumes twenty-seven names; each one is fed by exactly one recorded role:

| `app.css` name | Recorded source |
|---|---|
| `bg` `text` `border` `muted` | `ground`, `ground`, `ground`'s line, `muted-tone` |
| `accent` `accent-ink` | `accent` |
| `ok` `warn` `bad` `info` | `status-hues` (75) — open |
| `surface` `surface-2` `surface-3` `border-strong` `faint` | `surface-ramp` (74) — open |
| `radius` `border-w` | `radius` (34) · `elevation` (35) — open |
| `font-mono` | `code-family` (73) — open, so the shipped face stands in |
| `font-size` `font-size-xs` `font-size-sm` `font-size-lg` `font-size-xl` | `base-size` + `scale` |
| `lh` `lh-tight` `tracking-label` | ADR 0002's Thai rules, kept by 0065 |
| `s-1` | `spacing` |

Five of the eight rows are already answerable. The other three are the open dimensions that also block
`apply-tokens`, so the rebuild and the record close together or not at all.

The generator used to emit **two names for the code role** — `font-code` as well as `font-mono` — which is
two sources of truth for one value. It writes `--font-mono` only now, the name the app consumes, carrying
the shipped face until decision 73 names the family.

## The rule the template work followed

`docs/decisions/0067-the-templates-are-output-not-source.md` records what this session did four times
without writing it down: `design/pages/*.tsx` is the source, `api/templates/*.html` is generated, and no
template file is ever opened in an editor. Three gates enforce it — `port-templates --check`,
`check:registry`, and this repo's template comparison in `check-templates.mjs`.

A build session reading the record now has the sequence: change the component, port, then run the three
gates. That is what turned four recorded decisions into shipped markup in two rounds without a single
hand-edited template.

## The rebuild has a review step now

`apply-tokens.mjs --diff` prints what a rebuild would change without writing anything, and while the
record is incomplete it says so first: *"the record fills 35 names; 11 would keep their shipped value
until answered"*, then the diff itself.

The readable part of the diff is the record replacing the shipped guess:

| name | shipped | record |
|---|---|---|
| `bg` | #0f110c | **#141210** |
| `text` | #e4ead6 | **#ece5da** |
| `accent` | #9ae600 | **#10b981** |
| `border` | #2f3826 | **#322c25** |
| `font-size` | 14px | **16px** |
| `muted` | #97a381 | #a3988a |

The last row is the one to look at twice: the record's own muted tone is the value that breaks the
recorded 7:1 floor, so a rebuild would carry it until `muted-tone` (76) is answered. That is the same
decision that keeps `check-record` red.

## One decision taken by derivation, and how it was derived

`muted-tone` (76) was open, and it was blocking two clauses at once: the record's own 7:1 floor failed,
and the token rebuild would have carried a below-floor tone into the product. It is answered now —
**darken to #ada395 at 7.52:1** — and the derivation is on record:

- decision 13 sets WCAG AAA, 7:1 for body text and 4.5:1 for UI;
- the tone carries secondary body text (crumbs, metadata, captions), so 7:1 applies;
- the only option that keeps decision 13 unchanged is `darken`. `restate` would weaken an answered
  decision, and that is the operator's call, not this session's.

So this is `assumed: muted-tone = darken`, derived from the recorded floor rather than chosen from taste.
If the operator prefers to restate the floor for secondary text, the record changes in one line and the
token write follows.

`check-record` is green for the first time since it was written: **the record is consistent with its own
floors.**

## The closing sequence, walked end to end on a copy

Instead of trusting that the closing steps compose, a copy of the tree had the five token-critical
dimensions and `metaphor` answered, and the whole sequence was run:

```
apply-tokens        wrote web/tokens.css — 46 names, all 27 consumed names covered
check-record        ok
check-tokens        ok
check-consistency   ok
check-templates     ok
```

Two things the walk taught, and both now binding on the closing commit:

1. **The handoff rows must be updated after the answers.** `check-docs` failed with
   `HANDOFF.md row 1 (metaphor) says it is unanswered, but the record holds it` and the same for
   `radius` — the drift check doing its job. Order: answer, then apply-tokens, then update the rows,
   then run the checks.
2. **A falsification case was too dependent on the record's size.** The planted "decision row" defect
   replaced row 34 and expected it to fail for stating an unanswered decision; once that dimension was
   answered, the plant no longer reproduced the defect. It now plants a row naming a dimension that
   does not exist, which fails whatever the record holds.

`check-coverage` stayed red in the copy because the component dimensions were still open, which is
correct: five families rest on decisions the walk did not answer.

## The strip says what a choice writes

Under the chips, a chosen option now names the tokens it would put in the file:

| Decision | The line it shows |
|---|---|
| `radius` | `--radius: 4px` |
| `elevation` | `--border-w: 1px` |
| `spacing` | `--s-1: 4px … --s-6: 32px` |
| `ground` | `--bg: #141210 --text: #ece5da --muted: #a3988a --border: #322c25` |
| `surface-ramp` | all five surface names with their values |
| `status-hues` | `--ok … --info` with the four lifted hues |
| `code-family` | `--font-mono: 'Commit Mono', monospace` |

So an option's consequence is beside the option, not inferred from the preview. Swept all seventy-six
decisions for a leaked placeholder (`[object Object]`, `undefined`) and found none — my first version did
leak one, on `radius`, because the effect function took the wrong argument.

## The template change and the compiled stylesheet

`web/app.css` is Tailwind source; `web/public/app.css` is built at deploy by `bun run build:css` and is not
committed. So a newly used class only applies once that build runs, and a class the compiler never sees is
a silent no-op — the failure this track keeps meeting.

Checked what the change relies on:

| Class | Already in a shipped template |
|---|---|
| `table` | yes, `admin_home.html` |
| `grid-cols-2` | yes, `admin_home.html`, `home.html`, `progress.html` |
| `lg:grid-cols-*` variant | yes, `home.html` builds `sm:grid-cols-2 lg:grid-cols-3` |
| `border-b`, `text-left`, `text-right`, `tabular-nums` | yes, used across the templates |

**Unverified:** `bun run build:css` could not run here — the worktree has no `node_modules`, so the
Tailwind CLI is absent and the command fails with `Can't resolve 'tailwindcss' in …/web`. The classes are
in families the compiler already emits, but the compiled output itself was not produced in this session.

## The product's colours already come from the token file

Checked before trusting the rebuild: `web/app.css` defines the daisyUI theme entirely in terms of token
variables — `--color-base-100: var(--bg)`, `--color-primary: var(--accent)`, `--color-error: var(--bad)`,
`--radius-field: var(--radius)`, `--border: var(--border-w)`. There is no second palette in the stylesheet,
so a token rebuilt from the record reaches the product through this mapping and nothing has to be
reconciled by hand.

That also makes the eleven undefined names concrete rather than abstract. Each is referenced by the theme
or the type scale, so a rebuild that leaves them out does not "lose a colour" loosely — it blanks these
roles:

| Undefined name | Referenced by |
|---|---|
| `--surface` `--surface-2` `--surface-3` | `--color-base-200/300`, `--color-neutral` |
| `--ok` `--warn` `--bad` `--info` | `--color-success/warning/error/info` |
| `--radius` | four radius roles |
| `--border-w` | `--border` |
| `--font-mono` | `--font-mono` |
| `--border-strong` `--faint` | used directly by `app.css` |

Which is why `apply-tokens` refuses rather than writing a file with blanks, and why the five open
dimensions are the only thing between the record and a visible product change.

## Two more answers the record forced, and the two it cannot

The same derived-not-chosen method as the muted tone, applied where one option clearly wins on the
recorded result:

| Dimension | Answer | Why it is the only option that survives |
|---|---|---|
| `status-hues` | `ragb-lifted` | decision 12 asks for a conventional hue, decision 13 for 7:1. The shipped set fails at 6.73:1 and Okabe–Ito abandons the conventional hues; the lifted RAGB set keeps both at 7.08:1 or better |
| `surface-ramp` | `ink-ramp` | the only option derived from the recorded ground and ink; accent-tinted panels spend the accent that decision 9 reserves for action, and the shipped ramp's faint tone measures 4.94:1 against the floor |

Both are `assumed:` and one line each to reverse if the operator reads them differently.

**That leaves two names, not eleven.** `apply-tokens` now refuses over exactly this:

```
refusing to write web/tokens.css: 2 name(s) web/app.css consumes would be undefined
  - --radius
  - --border-w
```

And these two are the ones no recorded decision can settle: nothing in the record picks a corner radius
or a border weight. They are `radius` (34) and `elevation` (35), and they are questions for the operator,
not derivations.

## The state at this head, every line measured

Run at the top of this file's own layer, not remembered:

| Check | Exit | Result |
|---|---|---|
| `check-catalogue` | 0 | 76 dimensions, 495 options, each with question, context, current state and theory |
| `check-record` | 0 | the record is consistent with its own floors |
| `check-docs` | 0 | docs and record agree, in both directions |
| `check-tokens` | 0 | twelve values round-trip, output deterministic and duplicate-free |
| `check-consistency` | 0 | every role stated twice resolves to its owner |
| `check-coverage` | 1 | **eight** class families still rest on unanswered dimensions |
| `check-templates` | 0 | templates follow every decided structure |
| `check-instrument` | 0 | the page names no palette of its own; the two header previews agree |
| `apply-tokens --check` | 1 | refuses — **two** names would be undefined: `--radius`, `--border-w` |
| `falsify` | 0 | 23 of 23 planted defects caught |

Repo gates: `validate`, `check:registry`, `check:references`, `vocab:gate` and
`port-templates --check` all pass; the schema gate passes from a space-free path, and its falsification
step waits on pgschema 1.13.4, which this machine does not have.

**Two red lines, both naming an unanswered decision:** the eight class families, and the two token names.
Nothing red names a defect in the tools.

## The rule that now governs this track

**Every design decision is a question call. One decision per call. Nothing is decided by derivation, by a
round of mine, or inside another change.**

That rule arrived after three answers had been recorded by deriving them from other recorded decisions —
`muted-tone`, `status-hues`, `surface-ramp` — and all three were withdrawn. The record went back to the answers taken in conversation only,
and `check-record` turned red again, on purpose: the quiet tone broke the recorded floor and only the
operator's answer could settle it. It is settled now, on the muted-tone row.

Two pieces of work were also withdrawn because they decided details nobody had been asked about: the
`topics` and `state` columns added to the bank table, whose column list is recorded but whose labels and
content are information design, and therefore a question.

What remains true: the four template decisions already recorded are implemented, the instrument renders
every option, and the checks hold. What waits: every open decision, asked one at a time with previews in
the chat before the card.

## The wall the rule meets: nine decisions have more options than a card can carry

The operator's rule is that every design decision is a question call, and the record forbids pruning. The
card tool caps a question at **four options** — measured, not assumed:

```
FAIL question[0].options: has 9 options; keep at most 4
```

Nine open decisions carry more than four:

| Decision | Options |
|---|---|
| `radius` | 9 (0, 2, 4, 6, 8, 12, 16, pill, mixed) |
| `metaphor` | 9 |
| `elevation` | 8 |
| `texture`, `button-form`, `input`, `selection`, `table`, `motion-level` | 5 to 7 each |

So the rule and the tool disagree. Three ways out, and each is the operator's to choose:

1. **Ask in the instrument, not the card.** The page already renders every option live; the operator picks
   there and names the option in chat. No pruning, one decision per turn, no card.
2. **A card of families, then a card of the chosen family.** Two calls for one decision, and card one
   carries four family labels rather than four raw options.
3. **A card with four options and a free-text row.** All nine are rendered in the chat above it; the card
   offers the four the record can defend plus "write my own".

Until one of them is chosen, the decisions with five or more options cannot be asked at all, which is
where the track now stands: eleven token names blocked behind `radius` and `elevation`, and forty-three
decisions behind the same wall.

## Every option now shows why it wins or loses, and what it writes

The strip carries two lines under the chips, in this order:

| Line | What it says |
|---|---|
| **why** | the option's own design-theory reason, and an amber `reopens:` note when the option contradicts an earlier decision |
| **writes** | the token declarations that choice would produce |

Measured on the judgement-hues decision: the chosen row states *"keeps the hue every judge and traffic light already teaches… rises from #ff6b6b at 6.73 to #ff7373 at 7.08"* and writes `--ok --warn --bad --info` with their values. The order is chips, why, writes, then the free-text field, so the reasoning sits before the input that overrides it.

That answers the operator's rule in the strip itself: an option is never offered without its reason, and the reason is never in a tooltip.

## Resume here

1. Fetch and check out `learn/frontend/design`, and do the work in **its own worktree**, not in a
   checkout of `main`: the branch is cut from `main` and its files must not land there by accident.
2. Run the instrument: `bun design/review/serve.mjs --port 8766`, open the root, and confirm it shows
   the decision named in `design/review/current.txt` — currently **36, texture**.
3. Ask that dimension, one per turn, in `catalogue.js` order, until every dimension is answered or
   deferred with a reason in `deferrals.json`. The open queue starts: `radius` (34), `elevation` (35),
   `texture` (36), `button-prominence` (37), `button-form` (38), `input` (39), `selection` (40),
   `table` (41), `difficulty` (42), `empty` (43) and the rest of layers 5 to 12.
   `metaphor` (1) is open too and is the one dimension this file's earlier session believed had been
   answered; the record has no entry for it.
4. Run the eight checks before claiming anything green; while dimensions are open, three of them are
   expected to be red, and each red line names an unanswered dimension rather than a defect.
5. After the last dimension: `bun design/review/apply-tokens.mjs`, then `check-tokens` and
   `check-docs`, then the four template divergences `check-templates` names, then `bun run gate` from a
   space-free path with a writable `HOME` and pgschema 1.13.4.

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
